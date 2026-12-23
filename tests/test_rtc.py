#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Read the S2MPS19 RTC through a simulated ACPM MFD channel (b2l_rtc.h).

The simulated PMIC answers MFD requests on channel 2 as acpm_mfd.c describes:
a read byte in reply bits 8-15, a bulk read's bytes in words 2 and 3, the APM
status in bits 24-31. A reply the bootloader left behind must not be taken.
"""
import calendar
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / 'xnu-overlay/iokit/Kernel/arm'

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_rtc.h"
static uint32_t sram[B2L_ACPM_SRAM_BYTES / 4];
static uint8_t pmic[256];
static unsigned writes, latched, refuse_bulk, silent;
#define S(o) sram[(o) / 4]
enum { TABLE = 0x8000, ELEM = 16, LEN = 8 };
static uint32_t rd(void *c, uint32_t o) { (void)c; assert(o < B2L_ACPM_SRAM_BYTES && !(o & 3)); return S(o); }
static void wr(void *c, uint32_t o, uint32_t v) { (void)c; assert(o < B2L_ACPM_SRAM_BYTES && !(o & 3)); S(o) = v; }
static uint32_t chan(uint32_t id) { return TABLE + id * B2L_ACPM_CHANNEL_BYTES; }
static void reply(uint32_t id, const uint32_t *m) {
 uint32_t c = chan(id), f = S(S(c + B2L_ACPM_CH_RX_FRONT));
 memcpy(&S(S(c + B2L_ACPM_CH_RX_BASE) + f * ELEM), m, ELEM);
 S(S(c + B2L_ACPM_CH_RX_FRONT)) = (f + 1) % LEN;
}
static void apm(uint32_t id) {
 uint32_t c = chan(id);
 assert(id == B2L_RTC_CHANNEL);
 while (S(S(c + B2L_ACPM_CH_TX_REAR)) != S(S(c + B2L_ACPM_CH_TX_FRONT))) {
  uint32_t r = S(S(c + B2L_ACPM_CH_TX_REAR)), m[4];
  memcpy(m, &S(S(c + B2L_ACPM_CH_TX_BASE) + r * ELEM), ELEM);
  S(S(c + B2L_ACPM_CH_TX_REAR)) = (r + 1) % LEN;
  if (silent) continue;
  uint32_t type = (m[0] >> 8) & 0xf, reg = m[0] & 0xff, func = m[1] & 0xff, arg = (m[1] >> 8) & 0xff, status = 0;
  assert(type == B2L_RTC_TYPE && ((m[0] >> 12) & 0xf) == 0);
  if (func == B2L_RTC_FUNC_READ) {
   m[1] = (m[1] & 0xff) | (uint32_t)pmic[reg] << 8;
  } else if (func == B2L_RTC_FUNC_WRITE) {
   assert(reg == B2L_RTC_REG_UPDATE);          /* the only register ever written */
   writes++;
   pmic[reg] = (uint8_t)arg;
   if (arg & B2L_RTC_RUDR) latched++;
  } else {
   assert(func == B2L_RTC_FUNC_BULK && arg == B2L_RTC_NREGS && reg == B2L_RTC_REG_SEC);
   assert(latched);                            /* counters latched before the bulk read */
   if (refuse_bulk) status = 0x7;
   m[2] = m[3] = 0;
   for (unsigned i = 0; i < B2L_RTC_NREGS; i++) {
    if (i < 4) m[2] |= (uint32_t)pmic[reg + i] << (8 * i); else m[3] |= (uint32_t)pmic[reg + i] << (8 * (i - 4));
   }
  }
  m[1] = (m[1] & 0x00ffffffu) | status << 24;
  reply(id, m);
 }
}
static void mb(void *c, uint32_t o, uint32_t v) { (void)c; if (o == B2L_ACPM_INTGR0) apm(__builtin_ctz(v >> 16)); }
static void dl(void *c, uint32_t us) { (void)c; (void)us; }
static const struct b2l_acpm_io io = { NULL, rd, wr, mb, dl };
static void build(uint32_t id) {
 uint32_t c = chan(id), q = 0x100 * id;
 S(c + B2L_ACPM_CH_ID) = id;
 S(c + B2L_ACPM_CH_TX_REAR) = 0x1000 + q; S(c + B2L_ACPM_CH_TX_FRONT) = 0x1004 + q; S(c + B2L_ACPM_CH_TX_BASE) = 0x9000 + q * 2;
 S(c + B2L_ACPM_CH_RX_REAR) = 0x1008 + q; S(c + B2L_ACPM_CH_RX_FRONT) = 0x100c + q; S(c + B2L_ACPM_CH_RX_BASE) = 0xa000 + q * 2;
 S(c + B2L_ACPM_CH_LEN) = LEN; S(c + B2L_ACPM_CH_ELEM) = ELEM;
}
static void set_time(unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s) {
 pmic[5] = (uint8_t)s; pmic[6] = (uint8_t)mi; pmic[7] = (uint8_t)h; pmic[8] = 1 << 3; pmic[9] = (uint8_t)d;
 pmic[10] = (uint8_t)mo; pmic[11] = (uint8_t)(y - 2000);
}
/* Setting it (round 144): a chip whose counters move only with WUDR, and are read only after RUDR. */
static uint8_t chip[32], buffer[7], seen[7];
static int fails_at, calls, moved;
static int one(void *c, uint8_t reg, int value) {
 (void)c;
 if (++calls == fails_at) return -1;
 assert(reg <= 0x0B && reg != 1 && reg != 3 && reg != 4);              /* never WTSR/SMPL, the capacitor, the hundredths */
 if (value < 0) return reg >= B2L_RTC_REG_SEC ? seen[reg - B2L_RTC_REG_SEC] : chip[reg];
 assert(value <= 0xff && reg != B2L_RTC_REG_CTRL);
 if (reg >= B2L_RTC_REG_SEC) { buffer[reg - B2L_RTC_REG_SEC] = (uint8_t)value; return 0; }
 assert(reg == B2L_RTC_REG_UPDATE && !(value & 0x14));                  /* no alarm, no freeze */
 if (value & B2L_RTC_WUDR) { memcpy(&chip[B2L_RTC_REG_SEC], buffer, 7); moved++; }
 if (value & B2L_RTC_RUDR) memcpy(seen, &chip[B2L_RTC_REG_SEC], 7);
 chip[reg] = (uint8_t)(value & ~3);
 return 0;
}
static void setting(void) {
 uint8_t d[7];
 /* there and back, every 11 hours and a bit for a century, and the days of the week */
 for (int64_t t = 946684800; t < 4102444800; t += 40009) {
  assert(b2l_rtc_from_epoch(t, d) && b2l_rtc_to_epoch(d) == t);
  assert(d[3] == 1u << ((t / 86400 + 4) % 7) && !!(d[2] & 0x40) == ((d[2] & 0x1f) >= 12));
 }
 assert(!b2l_rtc_from_epoch(946684799, d) && !b2l_rtc_from_epoch(4102444800, d));
 assert(b2l_rtc_from_epoch(1798064642, d) && d[6] == 26 && d[5] == 12 && d[4] == 23 && d[3] == 1 << 3);        /* a Wednesday */
 chip[0] = B2L_RTC_MODEL24; chip[2] = 0x54; chip[11] = 19;
 assert(b2l_rtc_set(one, NULL, dl, 1798064642) == 0 && moved == 1 && b2l_rtc_to_epoch(&chip[5]) == 1798064642);
 assert(chip[2] == 0x40);                                               /* the other bits are kept, FREEZE and AUDR are not */
 /* a chip that answers nothing at some step: until the buffer is moved the counters are as they were */
 for (int i = 1; i <= 20; i++) {
  static const int8_t step[21] = { 0, 2, 4, 5, 5, 5, 5, 5, 5, 5, 6, 7, 7, 7, 7, 7, 7, 7, 7 };
  uint8_t was[7];
  memcpy(was, &chip[5], 7);
  calls = moved = 0; fails_at = i;
  const int e = b2l_rtc_set(one, NULL, dl, 1798064642 + 86400 * i);
  assert(e == step[i]);
  assert(e == 0 || e == 7 ? moved == 1 : !moved && !memcmp(was, &chip[5], 7));
 }
 fails_at = 0; moved = 0;
 chip[0] = 0; assert(b2l_rtc_set(one, NULL, dl, 1798064642) == 3 && !moved);
 chip[0] = 3; assert(b2l_rtc_set(one, NULL, dl, 1798064642) == 3 && !moved);
 assert(b2l_rtc_set(one, NULL, dl, 0) == 1 && !moved);
}
int main(void) {
 setting();
 uint8_t d[B2L_RTC_NREGS];
 int why;
 S(B2L_ACPM_INITDATA + B2L_ACPM_FW_CHANNELS) = TABLE;
 S(B2L_ACPM_INITDATA + B2L_ACPM_FW_AP_MAX) = 12;
 /* No channel 2 described: nothing is sent. */
 assert(b2l_rtc_read(&io, d, &why) == 0 && why == 1);
 build(B2L_RTC_CHANNEL);
 /* A stale reply with sequence 1 left by the bootloader, holding a wrong time. */
 uint32_t stale[4] = { 1u << 16, 0x00ff0000, 0x11111111, 0x11111111 };
 reply(B2L_RTC_CHANNEL, stale);
 pmic[B2L_RTC_REG_UPDATE] = 0x10 | 0x40;        /* FREEZE set, an unrelated high bit kept */
 set_time(2026, 12, 14, 18, 30, 5);
 int64_t t = b2l_rtc_read(&io, d, &why);
 assert(why == 0 && t > 0);
 assert(pmic[B2L_RTC_REG_UPDATE] == (0x40 | B2L_RTC_RUDR) && writes == 1);
 printf("%lld\n", (long long)t);
 set_time(2024, 2, 29, 23, 59, 59);
 printf("%lld\n", (long long)b2l_rtc_to_epoch(&pmic[5]));
 /* Before 2025 (a PMIC that lost its time) is refused, so is an impossible date. */
 assert(b2l_rtc_read(&io, d, &why) == 0 && why == 5);
 set_time(2030, 13, 1, 0, 0, 0);
 assert(b2l_rtc_read(&io, d, &why) == 0 && why == 5);
 set_time(2030, 1, 1, 0, 0, 0);
 refuse_bulk = 1;
 assert(b2l_rtc_read(&io, d, &why) == 0 && why == 4);
 refuse_bulk = 0;
 silent = 1;
 assert(b2l_rtc_read(&io, d, &why) == 0 && why == 2);
 silent = 0;
 assert(b2l_rtc_read(&io, d, &why) == calendar_2030);
 return 0;
}
'''


def main():
    expect_2030 = calendar.timegm((2030, 1, 1, 0, 0, 0))
    source = PROGRAM.replace('calendar_2030', '%dLL' % expect_2030)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        src, binary = tmp / 'rtc_test.c', tmp / 'rtc_test'
        src.write_text(source)
        subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-I', str(HEADER_DIR), str(src), '-o', str(binary)], check=True)
        run = subprocess.run([str(binary)], capture_output=True, text=True)
        assert run.returncode == 0, (run.stdout or '') + (run.stderr or '')[-1500:]
        got = [int(x) for x in run.stdout.split()]
        assert got == [calendar.timegm((2026, 12, 14, 18, 30, 5)), calendar.timegm((2024, 2, 29, 23, 59, 59))], got
    print('RTC: MFD latch and bulk read, stale reply dropped, leap day, refusals, and the clock set passed')


if __name__ == '__main__':
    main()
