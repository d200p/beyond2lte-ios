#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The two power chips' I2C messages (B2LBattery.cpp, B2LTorch.cpp) when the thread that waits for them is itself kept waiting.

Boot 157: the supplies' chip had taken a write, the controller had said so, and the thread came back more than 20 ms later: it took
the message for late, the telephoto's start for failed, and the lens was gone until the next boot. A message that is done is done.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
KERNEL = ROOT / "xnu-overlay/iokit/Kernel/arm"
TEST = r"""
#include <cassert>
#include <cstdint>
static uint64_t now, done_at, leap_at, leap; static unsigned length, sent, taken, finished, reads_of_time; static bool reading, answers = true, nobody;
struct Bus {
 unsigned transferLogs = 0;
 static uint64_t uptimeUS() { if (++reads_of_time == leap_at) now += leap; return now; }
 bool over() { return answers && now >= done_at && (reading || sent == length); }
 uint32_t r(unsigned off) {
  if (off == 0x30) return reading ? (over() && taken < length ? 0 : 1u << 24) | 0x100 : over() ? 0x1000100 : 0x1000000 | sent;
  if (off == 0x38) { assert(over() && taken < length); return 0x40 + taken++; }
  if (off == 0x24) return over() ? 0x80 | (nobody ? 1u << 10 : 0) : 0;
  return 0;
 }
 void w(unsigned off, uint32_t v) { if (off == 0x44) { length = v & 0xffff; reading = v >> 16 & 1; sent = taken = 0; done_at = now + 60; } if (off == 0x34) { assert(!reading && sent < length); sent++; } }
 void resetController() {} void quiesce() { finished++; }
 bool message(PARAMETERS);
};
#define IODelay(us) (now += (us))
#define b2l_diag_record(...) ((void)0)
#define B2L_TORCH_CHIP 0x2d
#define B2LBattery Bus
#define B2LTorch Bus
FUNCTION
int main() {
 Bus bus; uint8_t b[8] = { 1, 2 };
 for (unsigned rd = 0; rd < 2; rd++) for (unsigned at = 0; at < 20; at++) for (unsigned n = 1; n <= 8; n++) {
  /* the thread is away for 30 ms, after its at-th look at the clock */
  reads_of_time = 0; leap_at = at; leap = 30000; const uint64_t from = now;
  assert(bus.message(CHIP b, n, rd != 0)); assert(now - from < 31000); if (rd) for (unsigned i = 0; i < n; i++) assert(b[i] == 0x40 + i);
 }
 leap_at = 0;
 /* one that never ends does end, in its 20 ms; one nobody answers is no success, late or not */
 answers = false; { const uint64_t from = now; assert(!bus.message(CHIP b, 2, false) && now - from >= 20000 && now - from < 20100); } answers = true;
 nobody = true; for (leap_at = 0; leap_at < 5; leap_at++) { reads_of_time = 0; assert(!bus.message(CHIP b, 2, false)); }
 return 0;
}
"""


def message(name):
    text = (KERNEL / f"{name}.cpp").read_text(encoding="utf-8")
    found = re.search(r"\nbool\n" + name + r"::message\((.*?)\)\n\{\n.*?\n\}\n", text, re.S)
    return found.group(0), found.group(1)


def run(tmp, name, function, parameters):
    source = tmp / f"{name}.cpp"
    source.write_text(TEST.replace("PARAMETERS", parameters).replace("FUNCTION", function).replace("CHIP b", "0x69, b" if "addr" in parameters else "b"))
    subprocess.run(["c++", "-std=c++17", "-O1", "-w", str(source), "-o", str(tmp / name)], check=True)
    return subprocess.run([str(tmp / name)], capture_output=True).returncode


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        for name in ("B2LBattery", "B2LTorch"):
            function, parameters = message(name)
            assert run(folder, name, function, parameters) == 0, name
            before = function.replace("for (bool last = false; !last;) {\n\t\tlast = uptimeUS() - begin >= budgetUS;\n", "while (uptimeUS() - begin < budgetUS) {\n")
            assert before != function and run(folder, name + "Before", before, parameters) != 0, f"{name}: as it was, and not noticed"
    print("a message that is done is done, however late its thread: ok")
