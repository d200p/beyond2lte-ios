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
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from made_up_codec import HARNESS  # noqa: E402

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
#include "b2l_touch_power.h"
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
 for (unsigned reg = 0; reg < 0x200; reg++) { v = 0x28; const unsigned was = calls; const bool may = reg == 0x57 || reg == 0x61 /* round 171: the secure element's, off */ || reg == 0x47 || reg == 0x54 /* round 177: the memory card's, 2.8 V, off */; assert((b2l_pmic_rw(1, reg, 1, &v) == 0) == may); assert(calls == was + may); }
 for (unsigned x = 0; x < 256; x++) { v = (uint8_t)x; assert((b2l_pmic_rw(1, 0x61, 1, &v) == 0) == (x < 0x40)); }
 /* round 151: and the NFC controller's, on or off, at 1.8 V and nothing else */
 for (unsigned x = 0; x < 256; x++) { v = (uint8_t)x; assert((b2l_pmic_rw(1, 0x5b, 1, &v) == 0) == ((x & 63) == 44)); }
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
    "@@RW@@", cut(mali, "static bool\nb2l_pmic_may_write(", "bool\nb2l_mali_queue_idle("))

TEST = HARNESS + r'''
int main(void) {
 int16_t some[8];

 /* ---- a boot: nothing is touched, whatever is asked, until iOS opens it ---- */
 boot();
 assert(b2l_mic_open(0) == ENXIO && b2l_mic_ready(512, 0) == 0 && b2l_mic_take(some, 4, 0) == 0); b2l_mic_close(0);
 assert(b2l_mic_prepare(mark_read, mark_write) == 1);
 pass(5000000);
 assert(touches == 0 && pmic_calls == 0 && threads == 0 && written == 0 && !given_out);

 /* ---- iOS listens ---- */
 assert(b2l_mic_open(0) == 0 && threads == 1 && touches == 0);                 /* open() itself does nothing but ask */
 assert(b2l_mic_open(0) == EBUSY);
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
 assert(jumps <= 1 && b2l_mic_ready(9000, 0) <= 4096 && b2l_mic_ready(0, 0) == 0);

 /* ---- iOS stops: said at once, off half a second later, everything as found ---- */
 b2l_mic_close(0);
 assert(said("iOS stops listening") == 1 && said("MIC: bottom: RMS ") == 1 && said("MIC: top: RMS ") == 1 && said(": sound") == 2);
 assert(said("the two apart: RMS ") == 1 && !said("one signal twice") && !said("STANDS STILL"));
 pass(400000); assert(b2l_mic.up && l18 == 0xe8);
 pass(300000); assert(!b2l_mic.up && l18 == 0x28 && whole(found) == 0 && !awake && said("nobody listens") == 1);
 assert(!hear(512) && freed == 0);
 { const unsigned t = touches; pass(3000000); assert(touches == t); }

 /* ---- again: the same memory, no mark, no round for nobody, few words; close and open quickly: nothing is switched, and nothing old is heard ---- */
 forget(); const unsigned lines = said("B2L MIC:");
 { const uint64_t from = now_us; assert(b2l_mic_open(0) == 0); while (!hear(512)) { pass(10667); assert(now_us - from < 200000); }
   printf("first samples after %u ms, %u ms the first time of a kernel, %u codec writes\n", (unsigned)((now_us - from) / 1000), first_ms, codec_writes); }
 assert(ons == 3 && !strcmp(letters, "SD") && said("B2L MIC:") == lines + 1 && threads == 1 && marks_read == 1);
 b2l_mic_close(0); pass(300000);
 { const unsigned p = pmic_calls; const uint64_t from = made;
   assert(b2l_mic_open(0) == 0); assert(!hear(512)); pass(40000); has_last = false; assert(hear(512));
   assert((uint16_t)heard[0] >= (uint16_t)sample(from) || made > 20000);
   assert(b2l_mic.rtotal - 512 >= b2l_mic.start && pmic_calls == p); }
 pass(3000000); assert(b2l_mic.up); b2l_mic_close(0); pass(700000); assert(whole(found) == 0 && !b2l_mic.up);
 /* opened and closed before it is even up: up, and down again by itself */
 assert(b2l_mic_open(0) == 0); b2l_mic_close(0); pass(1000000); assert(!b2l_mic.up && whole(found) == 0 && l18 == 0x28);
 assert(b2l_mic.fails == 0);

 /* ---- the top microphone, and the volume's limit ---- */
 boot(); arg_mic = 2; arg_vol = 0xa0; listens(); assert(said("refused") == 1);
 pass(800000); assert(hear(512) && codec[0x700] == 0x16 && codec[0x329] == 0x90 && codec[0x300] == 0x80);
 assert(codec[0x708] == 0x16 && codec[0x21c] == 0x2232 && !memcmp(heard, heard2, 1024) && said("left the top microphone, right the top one"));
 b2l_mic_close(0); pass(700000); assert(whole(found) == 0 && !strcmp(letters, "SD"));       /* a short one: "done" when it is off */
 assert(said("MIC: top: RMS ") == 1 && !said("MIC: bottom: RMS ") && !said("the two apart"));
 boot_as('D'); arg_mic = 1; listens(); pass(300000); assert(hear(512) && codec[0x700] == 0x14 && codec[0x708] == 0x14 && codec[0x300] == 0x20);
 assert(codec[0x21c] == 0x2223 && !memcmp(heard, heard2, 1024) && !jumps); b2l_mic_close(0); assert(!said("MIC: top: RMS "));

 /* ---- one of the two that does not go on, gives nothing, or is the other one's signal ---- */
 boot_as('D'); wrong.no_top = true; listens(); pass(300000); assert(hear(512) && codec[0x700] == 0x14 && codec[0x708] == 0x14);
 assert(!memcmp(heard, heard2, 1024) && !jumps && said("the top microphone does not go on") == 1 && said("the bottom one twice") == 1);
 b2l_mic_close(0); pass(700000); assert(whole(found) == 0);
 boot_as('D'); wrong.no_main = true; listens(); pass(300000); assert(hear(512) && codec[0x700] == 0x16 && codec[0x708] == 0x16);
 assert(!memcmp(heard, heard2, 1024) && heard[1] == (int16_t)(heard[0] + 5) && said("the bottom microphone does not go on") == 1); b2l_mic_close(0);
 for (int still = 0; still < 2; still++) {                                    /* a constant, whatever it is: the other one instead, 50 ms later */
  boot_as('D'); (still ? wrong.main_still : wrong.top_still) = true; listens(); pass(300000);
  for (int i = 0; i < 6; i++) { assert(hear(512)); pass(10667); }
  assert(!memcmp(heard, heard2, 1024) && (uint16_t)(heard[1] - heard[0]) == (still ? 5 : 3));
  b2l_mic_close(0); assert(said("it STANDS STILL") == 1 && said("ZEROES only") == !still && said("the two apart") == 1);
  pass(100000); assert(b2l_mic_open(0) == 0); pass(50000); assert(hear(512) && !memcmp(heard, heard2, 1024));   /* known by now: at once */
 }
 boot_as('D'); wrong.one_signal = true; listens(); pass(300000); assert(hear(512)); b2l_mic_close(0); assert(said("one signal twice, NOT two microphones") == 1);
 boot_as('D'); arg_vol = 0x80; listens(); pass(300000); assert(hear(512) && codec[0x321] == 0x80 && said("+0.0 dB") == 1); b2l_mic_close(0);
 boot(); arg_mic = 0; assert(b2l_mic_prepare(mark_read, mark_write) == 0 && b2l_mic_open(0) == ENXIO);

 /* ---- the mark: one try that never ended leaves one more, two leave none; done stays done ---- */
 boot_as('S'); listens(); pass(3000000); assert(!strcmp(letters, "TD") && hear(512) && ons == 2);
 boot_as('D'); listens(); pass(3000000); assert(written == 0 && hear(512) && ons == 1);
 boot_as('F'); listens(); pass(3000000); assert(!strcmp(letters, "SD") && hear(512) && ons == 2);     /* the last start failed: afresh */
 /* a try that hung, then a codec that does not answer: that one stays counted. Done stays done, whatever fails later. */
 boot_as('S'); wrong.codec_gone = true; three_times("does not answer", true);
 boot_as('D'); wrong.codec_gone = true; listens(); pass(6000000); assert(b2l_mic.dead && written == 0 && letter == 'D');
 /* a codec that hears the slow clock only: found so once, and spoken to slowly from then on */
 boot_as('D'); wrong.slow_only = true; listens(); pass(3000000);
 assert(b2l_mic_slow && said("slowly from now on") == 1 && hear(512) && ons == 1 && !deaf && !b2l_mic.fails);
 boot_as('D'); listens(); pass(300000); assert(!b2l_mic_slow && hear(512));
 boot_as('T'); listens(); pass(3000000);
 assert(written == 0 && touches == 0 && pmic_calls == 0 && b2l_mic.dead && said("TWO TRIES NEVER ENDED") == 1 && !hear(512));
 b2l_mic_close(0); assert(b2l_mic_open(0) == ENXIO);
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
 listens(); pass(800000); assert(hear(512) && !deaf); b2l_mic_close(0); pass(700000); assert(whole(found) == 0 && l18 == 0x28 && !strcmp(letters, "SD"));
 static const uint8_t supply[][2] = { { 0xe8, 0x28 }, { 0x68, 0x28 }, { 0xff, 0x28 }, { 0x3f, 0x28 }, { 0x20, 0x20 }, { 0x28, 0x28 } };
 for (auto &v : supply) {
  boot(); l18 = v[0]; codec_power(); listens(); pass(800000); assert(hear(512) && l18 == 0xe8); b2l_mic_close(0); pass(700000);
  assert(whole(found) == 0 && l18 == v[1] && !said("did not go off"));
 }
 /* the supply does not obey at the end: said, the rest is put back all the same */
 boot_as('D'); listens(); pass(300000); pmic_fail_from = 0; b2l_mic_close(0); pass(700000);
 assert(said("supply did not go off") == 1 && whole(found) == 0);

 /* ---- it stops moving while iOS listens: off, and on again a second later ---- */
 boot(); listens(); pass(3000000); assert(hear(512));
 wrong.wdma_freezes = true; wrong.freeze_us = now_us; pass(600000);
 assert(said("WDMA1 stands still") == 1 && !b2l_mic.up && whole(found) == 0 && !hear(512));
 wrong.wdma_freezes = false; pass(1500000); has_last = false; assert(b2l_mic.up && hear(512) && jumps == 0);
 b2l_mic_close(0); pass(700000); assert(b2l_mic.fails == 0 && !b2l_mic.dead);

 /* and if it stops moving each time it comes up, the third time is the last */
 boot(); listens(); wrong.wdma_freezes = true; wrong.freeze_us = 0;
 for (int i = 0; i < 40 && !b2l_mic.dead; i++) { wrong.freeze_us = now_us + (b2l_mic.up ? 0 : 1u << 30); pass(200000); }
 assert(b2l_mic.dead && !b2l_mic.up && said("WDMA1 stands still") == 3 && said("failed 3 times") == 1 && whole(found) == 0 && l18 == 0x28);

 /* it does not stop when told, or wrote past its ring: never again in this boot, and its memory is not given back... */
 boot_as('D'); listens(); pass(300000); assert(hear(512)); wrong.wdma_goes_on = true;
 b2l_mic_close(0); pass(700000); assert(said("DOES NOT STOP") == 1 && b2l_mic.dead && !b2l_mic.up && l18 == 0x28 && freed == 0 && b2l_mic_open(0) == ENXIO);
 boot_as('D'); listens(); pass(300000); wrong.wdma_runs_over = true; pass(100000);
 b2l_mic_close(0); pass(700000); assert(said("WROTE PAST ITS RING") == 1 && b2l_mic.dead && whole(found) == 0 && b2l_mic_open(0) == ENXIO);
 /* ...and the first time, when iOS has heard nothing yet, the mark is not "done": twice, and this kernel lets it be */
 for (int again = 0; again < 2; again++) {
  const char left = again ? 'S' : 0;
  boot_as(left); wrong.wdma_runs_over = true; listens(); pass(5000000);
  assert(said("WROTE PAST ITS RING") == 1 && b2l_mic.dead && !b2l_mic.up && ons == 1 && !strcmp(letters, left ? "T" : "S") && whole(found) == 0);
 }

 /* ---- the phone goes off and stays on its charger ---- */
 boot(); prepared(); phone_off = true; b2l_mic_quiesce(); assert(!touches && !pmic_calls && !written && !threads);
 phone_off = false; assert(b2l_mic_open(0) == 0); pass(3000000); assert(!touches && !b2l_mic.up);            /* nothing starts any more */
 for (int lives = 0; lives < 2; lives++) {                                    /* its thread still runs, or has been stopped for good */
  boot_as('D'); listens(); pass(300000); assert(hear(512));
  const uint64_t from = now_us; phone_off = true; thread_lives = lives; b2l_mic_quiesce();
  assert(whole(found) == 0 && l18 == 0x28 && !b2l_mic.stage && now_us - from < (lives ? 200000u : 2000000u));
  assert(said("the phone goes off") == (unsigned)lives && said("by hand") == (unsigned)!lives);
 }
 /* and WDMA1 does not stop either: no wait of its may be a sleep */
 boot_as('D'); listens(); pass(300000); wrong.wdma_goes_on = phone_off = true; b2l_mic_quiesce(); assert(said("DOES NOT STOP") == 1 && l18 == 0x28 && !b2l_mic.stage);
 /* stopped half way up: what was touched is put back, and no more */
 boot_as('D'); prepared(); assert(!b2l_mic_look(&b2l_mic) && !b2l_mic_memory(&b2l_mic) && b2l_codec_wake(&b2l_mic, B2L_CODEC_MIC) &&
  b2l_codec_clock(&b2l_mic, B2L_CODEC_MIC) && b2l_mic_inputs_up(&b2l_mic) && b2l_mic.stage);
 phone_off = true; b2l_mic_quiesce(); assert(whole(found) == 0 && l18 == 0x28 && !b2l_mic.stage && !(at(X, 0x3100) & 1));

 /* ---- the word for what was heard ---- */
 boot_as('D'); quiet = 1; listens(); pass(300000); assert(hear(512)); b2l_mic_close(0);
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
