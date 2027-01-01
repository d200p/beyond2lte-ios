#!/usr/bin/env python3
"""Round 151: the headphone jack, B2LJack.h as it is, on the made-up phone of test_mic.py (made_up_codec.py).

- nothing is touched before iOS's sound server opens the device; the first look runs under its mark; the codec's line to the
  processor is tried without a plug; then the codec's core is off and only the jack is watched;
- headphones, a headset, in and out, found by the line, or by asking when the line does not get here; a plug that scrapes
  is told once; what iOS is told changes its number each time;
- what iOS plays comes out of the plug sample for sample, once, from the first turn after the start; a writer that stops
  leaves silence; the output goes off afterwards, and with a headset later, for its buttons;
- the buttons: play, louder, quieter, each pressed and let go once;
- the headset's own microphone and the phone's, one after the other, with and without music; the loudspeaker's bits stay;
- what can fail: the codec that does not take its watch, RDMA1 that does not move or does not stop, two tries that never
  ended, the phone going off while it plays. The microphones go on in every case.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from made_up_codec import HARNESS  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
sound = (ARM / "B2LSound.cpp").read_text(encoding="utf-8")
assert sound.index('#include "B2LMic.h"') < sound.index('#include "B2LJack.h"')
keyboard = (ARM / "hid/B2LHID.cpp").read_text(encoding="utf-8")
table = keyboard[keyboard.index("} keys[] = {"):]
assert [w for w in re.findall(r"kHIDUsage_\w+", table[:table.index("};")])][4] == "kHIDUsage_Csmr_PlayOrPause"       # (key 4: B2LJack.h)
assert "b2l_jack_line(!( *(volatile uint32_t*)(s->gpio+0x44)&4u));" in (ARM / "B2LInput.cpp").read_text(encoding="utf-8")

TEST = HARNESS + r'''
static void jack_boot(int in) {
 boot_as('D'); jack_allowed = true; plug = in; prepared();
 assert(b2l_jack_prepare() == 1 && !touches && !jack_threads);
 pass(3000000); assert(!touches && !pmic_calls && !tries[0]);
 assert(b2l_jack_open() == 0 && jack_threads == 1);
}
static uint32_t gen; static uint32_t state(void) { return b2l_jack_state(&gen); }
static void sleeps(void) {                                                     /* the core off, the watch on, all else as found */
 assert(!awake && !(l18 & 0xc0) && (pins_read(regs, 0xa0) & 1) && watching() && !line_low() && !b2l_mic.users && !b2l_mic.stage);
 at(P0, 0xa0) = found.r[P0][0xa0 / 4]; at(P0, 0xa4) = found.r[P0][0xa4 / 4];
 const uint32_t con = 0x10000001, dat = 0xd7;
 assert(whole(found) == 0); at(P0, 0xa0) = con; at(P0, 0xa4) = dat;
}
static void change(int now) { plug = now; jack_moved(); }

/* iOS's sound thread for the headphones: 512 frames at a time, on time */
static uint64_t written_f; static uint32_t taken_f;
static int16_t left_(uint64_t k) { return (int16_t)(uint16_t)(k * 3 + 1); }
static int16_t right_(uint64_t k) { return (int16_t)(uint16_t)(k * 5 + 7); }
static void plays(unsigned turns) {
 static int16_t lr[1024]; uint64_t at_us = now_us * 3;
 for (unsigned t = 0; t < turns; t++) {
  for (int i = 0; i < 512; i++) { lr[2 * i] = left_(written_f + i); lr[2 * i + 1] = right_(written_f + i); }
  taken_f += b2l_phones_sink(lr, 256); taken_f += b2l_phones_sink(lr + 512, 256); written_f += 512;
  at_us += 32000; if (at_us / 3 > now_us) pass(at_us / 3 - now_us);
 }
}
/* what came out from sample `from` on: silence, then the frames written, each once and in order, then silence. Returns how many. */
static uint32_t heard_out(uint32_t from) {
 uint32_t i = from, n = 0;
 while (i < out_n && !out_l[i] && !out_r[i]) i++;
 if (i == out_n) return 0;
 uint16_t k = (uint16_t)((uint16_t)(out_l[i] - 1) * 0xaaabu);
 for (; i < out_n && (out_l[i] || out_r[i]); i++, k++, n++) assert(out_l[i] == left_(k) && out_r[i] == right_(k));
 for (; i < out_n; i++) assert(!out_l[i] && !out_r[i]);
 return n;
}

/* a pair of so many ohm goes in and plays: what the codec was told */
static void plugged(double ohms, const char *word, unsigned level, uint16_t r466, uint16_t r46b, uint16_t r47d) {
 plug_ohms = ohms; hpd_asked = 0; change(1); pass(2500000); assert(state() == 1);
 if (word && said(word) != 1) { printf("%s", logged); assert(!"the ohms"); }
 assert(!(codec[0x299] & 0x8000)); assert(b2l_phones_open() == 0); written_f = 0; out_n = 0; pass(400000); plays(20);
 if (level) { assert(b2l_jack.up && (codec[0x419] & 0xff) == level && (codec[0x41d] & 0xff) == level && codec[0x466] == r466 && codec[0x46b] == r46b && codec[0x47d] == r47d); pass(100000); assert(heard_out(0) > 15 * 512); }
 else assert(!b2l_jack.up && !b2l_jack.no_sound);
 b2l_phones_close(); change(0); pass(4500000); assert(state() == 0 && !b2l_jack.up); logged[0] = 0;
}
int main(void) {
 /* ---- round 171: a codec that says other things too, as the real one: its line gets here all the same, and is quiet ---- */
 talks = true; jack_boot(0); pass(500000); assert(said("it gets here") == 1 && !said("low before that") && b2l_jack.line_works); sleeps();
 { const unsigned p = pmic_calls; pass(59000000); assert(pmic_calls == p); }
 change(2); pass(1500000); assert(state() == 3 && said("(the line said so)") == 1); assert(!line_low()); change(0); pass(1500000); assert(state() == 0); sleeps();
 /* ---- the ohms ---- */
 for (int trims = 0; trims < 3; trims++) {
  otp[0] = trims == 0 ? 0 : trims == 1 ? 0x80808080 : 0x8c7a8674; otp[1] = trims == 0 ? 0 : trims == 1 ? 0x8080 : 0x7b88;
  jack_boot(0); pass(500000); logged[0] = 0;
  plugged(8, "ohm (range 1): level 70, output stage 0\n", 0x70, 0xc21, 0x5ad5, 0x1027);
  plugged(16, "ohm (range 1): level 75, output stage 1\n", 0x75, 0xc21, 0x65ea, 0x203a);
  plugged(32, "ohm (range 1): level 77, output stage 2\n", 0x77, 0x21, 0x65ea, 0x203a);
  assert(hpd_asked == 1);
  plugged(80, "ohm (range 2): level 7e, output stage 2\n", 0x7e, 0x21, 0x65ea, 0x203a);
  plugged(300, "ohm (range 2): level 84, output stage 2\n", 0x84, 0x21, 0x65ea, 0x203a);
  plugged(2000, "(range 3): level 80, output stage 2\n", 0x80, 0x21, 0x65ea, 0x203a);
  plugged(1, ", a SHORT: it stays off\n", 0, 0, 0, 0);
  plugged(16, "ohm (range 1): level 75, output stage 1\n", 0x75, 0xc21, 0x65ea, 0x203a);                        /* nothing of the one before */
 }
 no_ohms = true; plugged(300, "the codec did not measure the headphones", 0x75, 0xc21, 0x65ea, 0x203a); no_ohms = false;
 /* half in, then all the way, without coming out: measured again, and it plays */
 plug_ohms = 0.5; change(1); pass(2500000); assert(b2l_phones_open() == 0); pass(3000000); assert(!b2l_jack.up); plug_ohms = 32; pass(7000000); assert(b2l_jack.up && (codec[0x419] & 0xff) == 0x77);
 b2l_phones_close(); change(0); pass(4500000); assert(state() == 0);
 /* round 174: half in while iOS plays, then out: known at once, and nothing is switched on for an empty jack; half in, then in, and it is a headset */
 plug_ohms = 0.5; change(1); pass(2500000); assert(b2l_phones_open() == 0); pass(1000000); logged[0] = 0; plug_ohms = 1e6; change(0); pass(700000);
 assert(state() == 0 && !b2l_jack.up && !said("the headphones play")); b2l_phones_close(); pass(4500000);
 plug_ohms = 0.5; change(1); pass(2500000); assert(state() == 1 && b2l_phones_open() == 0); plug_ohms = 32; plug = 2; pass(7000000); assert(b2l_jack.up && state() == 3 && b2l_mic.headset);
 b2l_phones_close(); change(0); pass(4500000); assert(state() == 0);
 /* a headset that is out again before it has been asked leaves no supply on */
 out_while_asked = true; change(2); pass(4500000); assert(!out_while_asked && state() == 0 && !b2l_mic.headset && !bias2()); plug_ohms = 20; otp[0] = otp[1] = 0; talks = false;
 /* ---- nothing in it: one look under the mark, the line tried, then asleep and quiet ---- */
 jack_boot(0); assert(state() == 0 && gen == 0);
 pass(500000); assert(!strcmp(tries, "Jj") && said("it gets here") == 1 && said("nothing in it now; it says so when that changes") == 1);
 sleeps();
 { const unsigned p = pmic_calls; pass(59000000); assert(pmic_calls == p); }      /* the line works: nobody asks for a minute */
 pass(3000000); sleeps();

 /* ---- headphones in ---- */
 { const uint64_t from = now_us; change(1); assert(line_low()); while (state() != 1) { pass(5000); assert(now_us - from < 900000); }
   printf("headphones known after %u ms", (unsigned)((now_us - from) / 1000)); }
 assert(gen == 1 && said("headphones are in (the line said so)") == 1 && !b2l_mic.headset); pass(1000000); sleeps();
 /* ---- iOS plays ---- */
 assert(b2l_phones_open() == 0 && b2l_phones_open() == EBUSY);
 { const uint64_t from = now_us; written_f = taken_f = 0; while (!taken_f) { plays(1); assert(now_us - from < 600000); }
   printf(", they play after %u ms", (unsigned)((now_us - from) / 1000)); }
 plays(940); assert(b2l_jack.resyncs == 1 && taken_f > 900 * 512);
 b2l_phones_close(); { const uint32_t w = taken_f; pass(500000); assert(heard_out(0) >= w - 600 && heard_out(0) <= w && to_the_ear); }
 assert(b2l_jack.up && fixes32 != 0 && !strcmp(tries, "JjP") && at(X, 0x40) == 0x122 && !keys[0]);
 pass(3200000); assert(!b2l_jack.up && !strcmp(tries, "JjPp") && said("the output is off: ") == 1); pass(300000); sleeps();
 /* again: no words of the registers, and a pause in the middle is silence, not a turn of the ring heard twice */
 assert(b2l_phones_open() == 0); { const unsigned lines = said("B2L MIC:"); out_n = 0; written_f = 0; pass(400000); plays(100); assert(said("B2L MIC:") <= lines + 1); }
 { const uint32_t n = out_n; (void)n; pass(1000000); assert(heard_out(0) > 95 * 512); out_n = 0; plays(50); pass(100000); assert(heard_out(0) >= 49 * 512); }
 /* round 174: the jack's thread 290 ms late, and what iOS wrote meanwhile is heard all the same */
 out_n = 0; written_f = 0; plays(20); jack_next = now_us; pass(500); jack_next = now_us + 290000; plays(60); pass(100000); assert(heard_out(0) >= 79 * 512);
 /* ---- pulled out while it plays ---- */
 { const uint64_t from = now_us; change(0); while (state()) { plays(1); assert(now_us - from < 500000); } printf(", out known after %u ms while playing", (unsigned)((now_us - from) / 1000)); }
 plays(20); assert(!b2l_jack.up && said("nothing in it any more (while it played)") == 1); b2l_phones_close(); pass(500000); sleeps(); assert(gen == 2 && !keys[0]);

 /* ---- a headset: scraping in, told once ---- */
 for (int i = 0; i < 9; i++) { change(i & 1 ? 0 : 2); pass(30000); }
 pass(1200000); assert(state() == 3 && gen == 3 && said("a headset is in") == 1 && said("30000, 30000, 30000 ohm: a headset with a microphone") == 1); sleeps();
 /* its buttons, once something has played, and for two minutes after */
 assert(b2l_phones_open() == 0); pass(2000000); assert(b2l_jack.up && b2l_mic.headset && bias2());
 button = 0; pass(400000); button = -1; pass(400000); assert(!strcmp(keys, "+4-4"));
 button = 2; pass(300000); button = 3; pass(400000); button = -1; pass(400000); assert(!strcmp(keys, "+4-4+1-1+2-2"));
 button = 1; pass(400000); button = -1; pass(300000); assert(!strcmp(keys, "+4-4+1-1+2-2"));      /* Android's voice button: nothing */
 b2l_phones_close(); pass(60000000); button = 0; pass(300000); button = -1; pass(300000); assert(strlen(keys) == 16 && b2l_jack.up);
 pass(61000000); assert(!b2l_jack.up); pass(500000); sleeps();
 /* ---- its microphone, by itself, then with music, then the phone's own, and back ---- */
 kind = 1; assert(b2l_mic_open(1) == 0); pass(600000); assert(hear(512) && codec[0x700] == 0x10 && codec[0x708] == 0x10 && (codec[0x300] & 0xa2) == 2);
 has_last = false; for (int i = 0; i < 100; i++) { assert(hear(512)); pass(10667); } assert(!jumps && !memcmp(heard, heard2, 1024) && heard[1] == (int16_t)(heard[0] + 7));
 out_n = 0; written_f = 0; assert(b2l_phones_open() == 0); pass(300000); has_last = false; for (int i = 0; i < 60; i++) { (void)hear(512); plays(1); } assert(jumps <= 1);
 assert(b2l_jack.up && b2l_mic.up && heard_out(0) > 50 * 512); jumps = 0;
 kind = 0; assert(b2l_mic_open(0) == 0); b2l_mic_close(1); pass(900000); has_last = false; assert(hear(512) && codec[0x700] == 0x14 && codec[0x708] == 0x16 && (codec[0x300] & 0xa2) == 0xa0);
 out_n = 0; plays(50); pass(100000); assert(heard_out(0) >= 48 * 512 && bias2());             /* the music did not notice */
 b2l_mic_close(0); pass(800000); assert(!b2l_mic.up && b2l_jack.up && !(codec[0x300] & 0xa2) && bias2() && !(at(X, 0x500) & 2) && (at(X, 0x500) & 1));
 out_n = 0; plays(50); pass(100000); assert(heard_out(0) >= 48 * 512);
 kind = 1; assert(b2l_mic_open(1) == 0); pass(600000); has_last = false; assert(hear(512));
 b2l_phones_close(); change(0); pass(1500000); assert(state() == 0 && !b2l_mic.up && said("the headset is out") == 1 && !hear(512) && !b2l_mic.fails && !b2l_mic.dead);
 /* nothing in it, and iOS still listens to the headset: nothing is touched; it closes, and the phone's own work */
 pass(8000000); assert(!b2l_mic.fails && said("there is no headset in the jack") >= 1); b2l_mic_close(1);
 kind = 0; assert(b2l_mic_open(0) == 0); pass(900000); has_last = false; assert(hear(512));
 /* a plug that goes in while the phone's microphones listen: the line is heard all the same, in and out, twice */
 for (int i = 0; i < 2; i++) { change(1); pass(1500000); assert(state() == 1 && hear(512)); change(0); pass(1500000); assert(state() == 0); (void)hear(512); has_last = false; }
 jumps = 0; b2l_mic_close(0); pass(1000000); sleeps(); assert(b2l_mic.fails == 0);

 /* ---- in the dark: the line all the same; nobody asks ---- */
 display_off = 1; change(2); pass(2000000); assert(state() == 3); change(0); pass(2000000); assert(state() == 0);
 { const unsigned p = pmic_calls; pass(300000000); assert(pmic_calls == p); } display_off = 0;

 /* ---- something in it at the start; a line that does not get here; b2l_jack=2 ---- */
 jack_boot(1); pass(1200000); assert(state() == 1 && gen == 1 && said("something is in it now") == 1); sleeps();
 jack_boot(0); no_line = true; pass(500000); assert(said("it does NOT get here") == 1); change(2); pass(3500000); assert(state() == 3 && said("a headset is in (asked)") == 1);
 change(0); pass(3500000); assert(state() == 0); display_off = 1; { const unsigned p = pmic_calls; pass(60000000); assert(pmic_calls == p); }
 display_off = 0; change(1); pass(3500000); assert(state() == 1); sleeps();
 /* a line that is stuck down later: a few looks in vain, then the codec is asked, and no more */
 jack_boot(0); pass(500000); line_stuck = true; pass(6000000); assert(said("stays down") == 1 && !b2l_jack.line_works); { const unsigned p = pmic_calls; pass(20000000); assert(pmic_calls - p <= 6 * 11); }
 change(1); pass(3500000); assert(state() == 1 && !b2l_jack.line_works); line_stuck = false; pass(500000); change(0); pass(1000000); assert(state() == 0 && b2l_jack.line_works);
 boot_as('D'); arg_jack = 2; jack_allowed = true; prepared(); assert(b2l_jack_prepare() && !b2l_jack_open()); pass(500000); change(1); pass(3500000); assert(state() == 1 && !said("tried:"));
 boot_as('D'); arg_jack = 0; prepared(); assert(!b2l_jack_prepare() && b2l_jack_open() == ENXIO && b2l_phones_open() == ENXIO && state() == 0);

 /* ---- round 156: a codec whose line is down whenever its core is on, for any look at it; or that says something else at first
  * than when it is let sleep. Each look asked for the next, 60 ms later, in the dark too: a third of a processor, all day
  * (boots 162 to 166). Now a few, and then it is asked now and then, and what is plugged in is found all the same ---- */
 for (int how = 0; how < 5; how++) {
  jack_boot(0); no_line = how < 2; line_wakes = how == 0 || how == 4; raw_late = how == 1 ? 40000 : how == 2 ? 9500 : how == 3 ? 16000 : how == 4 ? 12000 : 0;
  pass(500000); assert(state() == 0);
  { const unsigned l = b2l_jack.looks; pass(60000000); printf("%s%u", how ? ", " : "; looks in a minute with a line that lies: ", b2l_jack.looks - l); assert(b2l_jack.looks - l <= 31 + 10); }
  display_off = 1; pass(3000000); { const unsigned l = b2l_jack.looks; pass(300000000); printf(" (%u in five dark ones)", b2l_jack.looks - l); assert(b2l_jack.looks - l <= 6); } display_off = 0;
  assert(state() == 0 && !b2l_jack.dead);
  change(1); pass(3500000); assert(state() == 1); change(0); pass(4500000); assert(state() == 0);
 }
 raw_late = 0; line_wakes = no_line = false;

 /* ---- the microphone's supply does not come: headphones, and they play ---- */
 jack_boot(0); pass(300000); no_bias = true; change(2); pass(2500000); assert(state() == 1); assert(!b2l_phones_open()); written_f = 0; pass(400000); plays(30); pass(100000); assert(heard_out(0) > 25 * 512);

 /* ---- what can fail ---- */
 jack_boot(0); deaf_watch = true; pass(3000000); assert(b2l_jack.dead && !b2l_mic.jack && said("did not take its watch") == 1 && !strcmp(tries, "Jj") && state() == 0);
 assert(whole(found) == 0 && l18 == 0x28); assert(!b2l_mic_open(0)); pass(700000); assert(hear(512)); b2l_mic_close(0); pass(700000); assert(whole(found) == 0);
 jack_boot(0); tries_refused[0] = true; pass(3000000); assert(b2l_jack.dead && said("two tries never ended") == 1 && !writes && !pmic_calls && b2l_phones_open() == ENXIO);
 jack_boot(1); tries_refused[1] = true; pass(1000000); assert(state() == 1 && !b2l_phones_open()); pass(1000000); assert(b2l_jack.no_sound && !b2l_jack.up); b2l_phones_close(); assert(b2l_phones_open() == ENXIO);
 assert(!b2l_mic_open(0)); pass(700000); assert(hear(512)); b2l_mic_close(0);
 jack_boot(1); rdma_never = true; pass(1000000); assert(!b2l_phones_open()); pass(6000000);
 assert(said("NOT MOVING") == 3 && b2l_jack.no_sound && !b2l_jack.up && said("no headphones until the next boot") == 1); b2l_phones_close(); pass(500000); sleeps(); assert(state() == 1);
 jack_boot(1); pass(1000000); assert(!b2l_phones_open()); pass(600000); assert(b2l_jack.up); rdma_goes_on = true; b2l_phones_close(); pass(3500000);
 assert(said("RDMA1 DOES NOT STOP") == 1 && b2l_jack.no_sound && !b2l_jack.up && b2l_phones_open() == ENXIO);
 jack_boot(0); pass(1000000); wrong.codec_gone = true; change(1); pass(10000000); assert(b2l_jack.dead && state() == 0 && whole(found) == 0); wrong.codec_gone = false;
 assert(!b2l_mic_open(0)); pass(700000); assert(hear(512)); b2l_mic_close(0);

 /* ---- the phone goes off while it plays and listens; its threads still run, or have been stopped for good ---- */
 for (int lives = 0; lives < 2; lives++) {
  jack_boot(2); pass(1500000); assert(state() == 3 && !b2l_phones_open() && !b2l_mic_open(1)); pass(900000); assert(b2l_jack.up && b2l_mic.up);
  phone_off = true; thread_lives = lives; if (lives) { b2l_mic.gone = true; thread_lives = false; IOLockLock(&jack_lock); phone_off = false; (void)b2l_jack_step(&b2l_jack, &b2l_mic); phone_off = true; IOLockUnlock(&jack_lock); assert(!b2l_jack.up); thread_lives = true; }
  b2l_mic_quiesce(); assert(!b2l_mic.stage && !b2l_mic.users && whole(found) == 0 && l18 == 0x28 && !(at(X, 0x1100) & 1));
 }
 puts(""); puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "jack.cpp", Path(tmp) / "jack"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run(["clang++", "-std=c++17", "-g", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
                    "-Wno-missing-field-initializers", "-fsanitize=address,undefined", "-I", str(ARM), str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
    assert run.returncode == 0 and run.stdout.strip().endswith("PASS"), run.stdout + run.stderr[-3000:]
    # round 179: the table of rounds 171 to 178 asked the chip for mask bits it has not: no jack in any start of the phone (boots 185 to 197)
    header = (ARM / "B2LJack.h").read_text(encoding="utf-8")
    good = "{ 0x1846, 0x0030, 0x0000, 0 }"
    assert header.count(good) == 1
    (Path(tmp) / "B2LJack.h").write_text(header.replace(good, "{ 0x1846, 0xffff, 0xffcf, 0 }"), encoding="utf-8")
    subprocess.run(["clang++", "-std=c++17", "-O1", "-w", "-I", tmp, "-I", str(ARM), str(src), "-o", str(exe)], check=True)
    assert subprocess.run([str(exe)], capture_output=True, text=True, timeout=300).returncode != 0, "the old table went unnoticed"
print("test_jack: ok,", run.stdout.split("\n")[0])
