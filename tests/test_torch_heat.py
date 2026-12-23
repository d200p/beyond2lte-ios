#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""B2LTorch.cpp: a light left on goes out when the battery passes 45 C.

It was looked at only when somebody asked for the light: a flashlight forgotten in a pocket was never asked again. The
light's functions are taken from the file; the chip, the pins, the timer and the battery are made up.
"""
import os, pathlib, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
arm = root / 'xnu-overlay/iokit/Kernel/arm'
source = (arm / 'B2LTorch.cpp').read_text(encoding='utf-8')
code = source[source.index('void\nB2LTorch::dark()'):source.index('bool\nB2LTorch::start(')]
cameras = code.index('/* 0: done; anything else: the chip did not answer')         # (the cameras' way to the same chip: its own test)
code = code[:cameras] + code[code.index('void\nB2LTorch::fire('):]
ask = [l for l in source.split('\n') if l.startswith(('\tIOReturn ask(', '\tstatic IOReturn asked('))]
body = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include "b2l_torch_model.h"
typedef int IOReturn;
enum { kIOReturnSuccess, kIOReturnNotReady, kIOReturnBusy, kIOReturnIOError };
class OSObject {};
static uint64_t now_ms, due_ms;
struct IOTimerEventSource { void setTimeoutMS(uint32_t ms) { due_ms = now_ms + ms; } };
static int gate;
struct IOWorkLoop {
    typedef IOReturn (*Action)(OSObject *, void *, void *, void *, void *);
    IOReturn runAction(Action action, OSObject *target, void *a) { gate++; const IOReturn r = action(target, a, NULL, NULL, NULL); gate--; return r; }
};
static unsigned lines;
#define b2l_diag_record(...) (lines++)
static int battery = 2500; static bool known = true;
extern "C" bool b2l_battery_temperature_centi(int *centi) { *centi = battery; return known; }
extern "C" int b2l_torch_set(uint32_t permille);
static uint8_t blocks[2][0x100], chip[256];
class B2LTorch : public OSObject {
public:
    uint8_t *gpio0 = blocks[0], *gpio1 = blocks[1];
    IOWorkLoop *loop; IOTimerEventSource *timer;
    unsigned stage = 3, secs = 2, code = 3;
    bool ready = false, lit = false, testDone = false, led = false;
    bool get(uint8_t reg, uint8_t *v) { assert(gate); *v = chip[reg]; return true; }
    bool put(uint8_t reg, uint8_t v) { assert(gate && b2l_torch_writable(reg)); chip[reg] = v; return true; }
    bool look() { return true; }
    void pin(uint8_t *bank, unsigned number, bool high) { assert(gate); if (bank == blocks[0] + B2L_TORCH_GPG2 && number == B2L_TORCH_PIN) led = high; }
    void dark();
    bool tooHot(int *centi);
    static void fire(OSObject *owner, IOTimerEventSource *sender);
    IOReturn setLevel(uint32_t permille);
@ASK@
};
static B2LTorch *gB2LTorch;
@CODE@
static B2LTorch torch;
static IOTimerEventSource timer_;
static void pass(uint64_t ms)
{
    const uint64_t end = now_ms + ms;
    while (due_ms != 0 && due_ms <= end) { now_ms = due_ms; due_ms = 0; gate++; B2LTorch::fire(&torch, &timer_); gate--; }
    now_ms = end;
}
static void start(unsigned stage)
{
    static IOWorkLoop loop_;
    torch = B2LTorch(); torch.loop = &loop_; torch.timer = &timer_; torch.stage = stage;
    gB2LTorch = NULL; battery = 2500; known = true;
    timer_.setTimeoutMS(15001);
}
int main(void)
{
    start(3);
    assert(b2l_torch_set(1000) == kIOReturnNotReady);
    pass(20000);
    assert(!torch.led && torch.testDone && due_ms == 0);            /* ready, dark, and no timer going */
    assert(b2l_torch_set(1000) == kIOReturnSuccess && torch.led && gate == 0);
    pass(600000);
    assert(torch.led);                                              /* a cool battery: as long as one likes */
    battery = 4500; pass(60000); assert(torch.led);
    battery = 4501; pass(B2L_TORCH_WATCH_MS);
    assert(!torch.led && !torch.lit);                               /* and out when it is hot, nobody asking */
    pass(600000); assert(due_ms == 0);
    assert(b2l_torch_set(500) == kIOReturnBusy && !torch.led);
    battery = 3000;
    assert(b2l_torch_set(500) == kIOReturnSuccess && torch.led);
    assert(b2l_torch_set(0) == kIOReturnSuccess && !torch.led);
    pass(600000); assert(!torch.led && due_ms == 0);                /* put out by hand: the timer ends by itself */
    /* the test at boot (b2l_torch=2): two seconds, as before */
    start(2);
    pass(15001); assert(torch.led);
    pass(1999); assert(torch.led);
    pass(1); assert(!torch.led && torch.testDone);
    assert(b2l_torch_set(1000) == kIOReturnSuccess);
    battery = 5000; pass(B2L_TORCH_WATCH_MS); assert(!torch.led);
    return 0;
}
'''.replace('@CODE@', code).replace('@ASK@', '\n'.join(ask))
with tempfile.TemporaryDirectory(prefix='b2l-torch-') as td:
    p = pathlib.Path(td)
    (p / 't.cpp').write_text(body)
    cc = os.environ.get('CXX') or shutil.which('clang++') or 'clang++'
    subprocess.run([*cc.split(), '-std=gnu++17', '-Wall', '-Wextra', '-Werror', '-I', str(arm), str(p / 't.cpp'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('a light left on and a hot battery PASS')
