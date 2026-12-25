#!/usr/bin/env python3
"""Round 127 (boot 127: "the sound is there, but of low quality").

Two halves, both compiled as they are in the sources:

- userspace/hakios-audio/b2l_speaker.h, what the speaker is given: full scale
  never cut (limited, with a clean sine left), the lows taken away, 3 dB more
  for the quiet parts, silence exactly silent again, the same samples however
  the HAL divides them into cycles;
- b2l_audio_amp_gain() of B2LAudio.h on a made-up amplifier: turned down to
  13.5 dB, never up, left alone when asked.

Round 130: two speakers, each its channel (the first out the bottom one's,
the second the top one's, with its lows taken away from 300 Hz), no 3 dB any
more, and the amplifier at Android's 17.5 dB (tests/test_audio_two_speakers.py
has the kernel's service).
"""
from pathlib import Path
import math
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
kernel = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LAudio.h").read_text(encoding="utf-8")
plugin = (ROOT / "userspace/hakios-audio/audio_plugin.c").read_text(encoding="utf-8")
assert "!speaker_write(sink, buffer, frames)" in plugin and "write(sink, buffer" not in plugin.replace("speaker_write(sink, buffer", "")
assert "b2l_audio_amp_gain(b, a) == 2" in kernel
# round 151: asked of the kernel at each start of the speaker, not once for ever
assert "ioctl(sink, _IOR('r', 4, uint32_t), &guarded)" in plugin and 'say("hakios: audio: playing\\n");\n\t\t\tspeaker_begins();' in plugin
device = (ROOT / "xnu-overlay/bsd/kern/b2l_hakios_dev.h").read_text(encoding="utf-8")
assert "#define B2L_HAUD_GUARDED    _IOR('r', 4, uint32_t)" in device
start = kernel.index("#define B2L_CS_AMP_GAIN")
gain = kernel[start:kernel.index("\n}\n", start) + 3].replace("nullptr", "NULL")


def step(hz):
    """2 cos w and sin w: a sine by recurrence, so that the test needs no libm."""
    w = 2 * math.pi * hz / 48000
    return "%.17g, %.17g" % (2 * math.cos(w), math.sin(w))


TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "b2l_speaker.h"
#define N 48000
static int16_t in[2 * N], out[2 * N], other[2 * N];
static void sine(double twocos, double sin1, double level) {
 double a = 0, b = sin1;
 for (int i = 0; i < N; i++) { double c = twocos * b - a; in[2 * i] = in[2 * i + 1] = (int16_t)(a * level); a = b; b = c; }
}
static int top(const int16_t *s, int from, int to) {
 int m = 0;
 for (int i = from; i < to; i++) { int v = s[2 * i] < 0 ? -s[2 * i] : s[2 * i]; m = v > m ? v : m; }
 return m;
}
/* how much of the last half second is not the sine itself, against it: its own recurrence gives what is left over */
static double dirt(double twocos) {
 double e = 0, p = 0;
 for (int i = N / 2; i < N - 1; i++) {
  double r = out[2 * i + 2] - twocos * out[2 * i] + out[2 * i - 2];
  e += r * r; p += (double)out[2 * i] * out[2 * i];
 }
 return e / p;
}
struct b2l_aud_bus { int unused; };
static uint32_t reg06c04; static int bus_dead; static uint32_t boot_arg = 17; static int have_arg; static unsigned writes;
static const char *const b2l_aud_name[2] = { "bot@40", "rcv@41" };
static void PE_parse_boot_argn(const char *n, void *p, size_t s) { (void)n; if (have_arg) memcpy(p, &boot_arg, s); }
static unsigned b2l_aud_read32(struct b2l_aud_bus *b, uint8_t a, uint32_t r, uint32_t *v) {
 (void)b; assert((a == 0x40 || a == 0x41) && r == 0x06c04); *v = reg06c04; return bus_dead;
}
static unsigned b2l_aud_upd(struct b2l_aud_bus *b, uint8_t a, uint32_t r, uint32_t m, uint32_t v, void *t) {
 (void)b; (void)a; (void)t; assert(r == 0x06c04 && m == 0x3e0 && !(v & ~m)); reg06c04 = (reg06c04 & ~m) | v; writes++; return 0;
}
static char said[256];
#define b2l_diag_record(...) ((void)snprintf(said, sizeof(said), __VA_ARGS__))
@GAIN@
static uint32_t gain_from(uint32_t code, int dead) {
 struct b2l_aud_bus bus = { 0 };
 reg06c04 = code << 5 | 0x11; bus_dead = dead; writes = 0;
 unsigned r = b2l_audio_amp_gain(&bus, 0);
 assert(dead ? r == 2 : r == 0);
 assert((reg06c04 & 0x1f) == 0x11);          /* the PDM path's gain, untouched */
 return reg06c04 >> 5;
}
int main(void) {
 struct b2l_speaker s = { 0 };
 /* full scale, 1 kHz: turned down, not cut */
 sine(@K1@, 32767);
 b2l_speaker_process(&s, in, out, N);
 assert(top(out, 0, N) <= 31128 && top(out, N / 2, N) > 29500);
 assert(dirt(@C1@) < 1e-5);
 /* round 130: the second channel is the top speaker's, through its own filter: as loud at 1 kHz, not the same samples */
 assert(top(out + 1, 0, N) <= 31128 && top(out + 1, N / 2, N) > 29500 && memcmp(out, out + 1, sizeof(out) - sizeof(out[0])));
 /* the same, in cycles of every size */
 struct b2l_speaker t = { 0 };
 for (int at = 0, n = 1; at < N; at += n, n = n % 700 + 37) { if (n > N - at) n = N - at; b2l_speaker_process(&t, in + 2 * at, other + 2 * at, (uint32_t)n); }
 assert(!memcmp(out, other, sizeof(out)));
 /* a quiet one: as it came (round 130: the 3 dB are gone) */
 memset(&s, 0, sizeof(s)); sine(@K1@, 3276);
 b2l_speaker_process(&s, in, out, N);
 assert(top(out, N / 2, N) > 3240 && top(out, N / 2, N) < 3290);
 assert(top(out + 1, N / 2, N) > 3230 && top(out + 1, N / 2, N) < 3290);
 /* after a loud second the limiter lets go within 400 ms */
 memset(&s, 0, sizeof(s)); sine(@K1@, 32767); b2l_speaker_process(&s, in, out, N);
 sine(@K1@, 3276); b2l_speaker_process(&s, in, out, N);
 assert(top(out, 19200, N) > 3240 && top(out + 1, 19200, N) > 3230);
 /* 45 Hz: 24 dB less than it came for the bottom speaker, 33 dB less for the top one */
 memset(&s, 0, sizeof(s)); sine(@K45@, 16000);
 b2l_speaker_process(&s, in, out, N);
 assert(top(out, N / 2, N) < 16000 * 0.0631 * 1.05 && top(out, N / 2, N) > 16000 * 0.0631 * 0.9);
 assert(top(out + 1, N / 2, N) < 16000 * 0.0225 * 1.08 && top(out + 1, N / 2, N) > 16000 * 0.0225 * 0.9);
 /* 180 Hz: 3 dB less at the bottom, 9.4 dB less at the top */
 memset(&s, 0, sizeof(s)); sine(@K180@, 16000);
 b2l_speaker_process(&s, in, out, N);
 assert(top(out, N / 2, N) > 16000 * 0.70 && top(out, N / 2, N) < 16000 * 0.72);
 assert(top(out + 1, N / 2, N) > 16000 * 0.33 && top(out + 1, N / 2, N) < 16000 * 0.35);
 /* silence after sound: exactly zero, the amplifier's power-down counts on it */
 memset(in, 0, sizeof(in));
 b2l_speaker_process(&s, in, out, N); b2l_speaker_process(&s, in, out, N);
 assert(top(out, 0, N) == 0 && top(out + 1, 0, N - 1) == 0);
 assert(s.bottom.z1 == 0 && s.bottom.z2 == 0 && s.top.z1 == 0 && s.top.z2 == 0);
 /* the loudest there is, square: within the top */
 for (int i = 0; i < N; i++) in[2 * i] = in[2 * i + 1] = i / 24 % 2 ? -32768 : 32767;
 b2l_speaker_process(&s, in, out, N);
 assert(top(out, 0, N) <= 31128 && top(out + 1, 0, N - 1) <= 31128);
 /* round 130: each speaker plays its own channel, whatever the other's holds */
 memset(&s, 0, sizeof(s)); sine(@K1@, 8000);
 b2l_speaker_process(&s, in, out, N);
 for (int i = 0; i < N; i++) in[2 * i + 1] = (int16_t)-in[2 * i + 1];   /* the top's turned over: the half sum is silence */
 memset(&t, 0, sizeof(t));
 b2l_speaker_process(&t, in, other, N);
 for (int i = 0; i < N; i++) assert(other[2 * i] == out[2 * i] && other[2 * i + 1] == -out[2 * i + 1]);
 assert(top(other, N / 2, N) > 7900 && top(other, N / 2, N) < 8010 && top(other + 1, N / 2, N - 1) > 7900);
 /* round 151: a speaker its amplifier protects gets its samples as they came, the other is filtered as ever, whatever
  * came before; and they are measured all the same */
 for (uint32_t g = 1; g < 4; g++) {
  static struct b2l_speaker u; static int16_t both[2 * N];
  memcpy(&u, &t, sizeof(u)); u.frames = u.bottom2 = u.top2 = 0; u.guarded = g;
  memset(&t, 0, sizeof(t));
  b2l_speaker_process(&u, in, both, N);
  for (int i = 0; i < N; i++) { assert(!(g & 1) || both[2 * i] == in[2 * i]); assert(!(g & 2) || both[2 * i + 1] == in[2 * i + 1]); }
  assert(u.frames == N && u.bottom2 && u.top2 && ((g & 1) || top(both, N / 2, N) == top(other, N / 2, N)));
  u.guarded = 0; b2l_speaker_process(&u, in, both, N);             /* and filtered again when it no longer is */
  for (int i = N; i < 2 * N; i++) { const int d = both[i] - other[i]; assert(d >= -1 && d <= 1); }
 }
 /* a top channel alone leaves the bottom speaker silent, and the other way round */
 memset(&t, 0, sizeof(t)); for (int i = 0; i < N; i++) in[2 * i] = 0;
 b2l_speaker_process(&t, in, other, N);
 assert(top(other, 0, N) == 0 && top(other + 1, N / 2, N - 1) > 7900);
 memset(&t, 0, sizeof(t)); sine(@K1@, 8000); for (int i = 0; i < N; i++) in[2 * i + 1] = 0;
 b2l_speaker_process(&t, in, other, N);
 assert(top(other + 1, 0, N - 1) == 0 && top(other, N / 2, N) > 7900);
 sine(@K1@, 8000); for (int i = 0; i < N; i++) in[2 * i + 1] = (int16_t)-in[2 * i + 1];
 memset(&t, 0, sizeof(t)); b2l_speaker_process(&t, in, other, N);
 /* and what came was measured: the same strength in both, nothing in the sum, all of it in the difference */
 assert(t.frames == N && t.bottom2 == t.top2 && t.sum2 == 0 && t.difference2 == t.bottom2);
 assert(b2l_speaker_tenths_under(t.bottom2, t.frames) == 153);     /* a sine of 8000: 12.25 dB + 3.01 under full scale */
 assert(b2l_speaker_tenths_under(t.sum2, t.frames) >= 999 && b2l_speaker_tenths_under(1, 0) >= 999);
 assert(s.sum2 == s.bottom2 && s.difference2 == 0);                /* the same sound in both: no difference */
 /* the measure itself: full scale, a quarter of it, the smallest there is */
 assert(b2l_speaker_tenths_under(1ull << 30, 1) == 0 && b2l_speaker_tenths_under(1ull << 26, 1) == 120);
 assert(b2l_speaker_tenths_under(3ull << 28, 1) == 15);            /* 0.75 of the power: 1.25 dB, 1.5 by the straight line */
 assert(b2l_speaker_tenths_under(480000, 48000) == 805 && b2l_speaker_tenths_under(48000, 48000) == 903);   /* 80.3 and 90.3 dB */
 /* the amplifier (round 130: Android's 17, it was 13) */
 assert(gain_from(19, 0) == 17 && writes == 1 && strstr(said, "starts at 19.5 dB, now 17.5 dB"));
 assert(gain_from(17, 0) == 17 && writes == 0);
 assert(gain_from(13, 0) == 13 && writes == 0);
 assert(gain_from(0, 0) == 0 && writes == 0);          /* never louder than the chip's own */
 assert(gain_from(19, 1) == 19 && writes == 0);
 have_arg = 1; boot_arg = 13; assert(gain_from(19, 0) == 13);          /* round 127's, by the boot argument */
 boot_arg = 8; assert(gain_from(19, 0) == 8);
 boot_arg = 99; assert(gain_from(19, 0) == 19 && writes == 0);
 puts("PASS");
 return 0;
}
'''
TEST = (TEST.replace("@GAIN@", gain).replace("@K1@", step(1000)).replace("@K45@", step(45)).replace("@K180@", step(180))
        .replace("@C1@", step(1000).split(",")[0]))
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "speaker.c", Path(tmp) / "speaker"
    src.write_text(TEST)
    subprocess.run(["clang", "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(ROOT / "userspace/hakios-audio"), str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr[-1500:]
print("test_speaker_sound: ok")
