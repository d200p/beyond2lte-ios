#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""When backboardd ends, the brightness service is withdrawn only if it can be why (B2LBacklight.h).

Boot 141: backboardd ended 103 s in for another reason, the service went, and the next sleep of the screen ended SpringBoard."""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
text = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LBacklight.h").read_text(encoding="utf-8")
def function(head):
    part = text[text.index(head):]
    return part[:part.index("\n}\n") + 3]
state = text[text.index("static AppleARMBacklight *gB2LBacklight;"):text.index("void\nAppleARMBacklight::range(")]
HEAD = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
typedef int IOReturn;
enum { kIOReturnSuccess, kIOReturnBadArgument };
struct OSObject { void release() {} };
struct OSNumber : OSObject { uint32_t v; uint32_t unsigned32BitValue() { return v; } };
struct OSSymbol : OSObject { const char *getCStringNoCopy() const { return "key"; } };
struct OSDictionary : OSObject {
 const char *key; OSNumber n;
 OSObject *getObject(const char *k) { return strcmp(k, key) == 0 ? &n : nullptr; }
 unsigned getCount() { return 1; }
};
struct OSCollectionIterator : OSObject { static OSCollectionIterator *withCollection(OSDictionary *) { return nullptr; } OSObject *getNextObject() { return nullptr; } };
#define OSDynamicCast(type, x) ((type *)(x))
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
static char said[256];
#define b2l_diag_record(...) snprintf(said, sizeof(said), __VA_ARGS__)
struct AppleARMBacklight { unsigned logged; int ended; IOReturn setProperties(OSObject *); void terminate() { ended++; } void release() {} };
struct AppleCLCD { unsigned asked; void brightnessAsk(uint32_t, bool) { asked++; } };
static AppleCLCD panel, *gB2LCLCD = &panel;
"""
TEST = r"""
static int after(const char *key, uint64_t lived) {
 AppleARMBacklight service = {}; OSDictionary d; d.key = key; d.n.v = 155u << 16;
 gB2LBacklight = &service; gB2LBacklightUsed = false; said[0] = 0;
 if (key != nullptr) assert(service.setProperties(&d) == kIOReturnSuccess);
 b2l_backlight_backboardd_ended(lived);
 assert((gB2LBacklight == nullptr) == (service.ended == 1) && said[0] != 0);
 return service.ended;
}
int main() {
 assert(after(nullptr, 3) == 1 && strstr(said, "withdrawn") != nullptr);         /* it may be why: gone */
 assert(after("CompensationTweak", 20) == 1);                                    /* no level set yet */
 assert(after(nullptr, 120) == 0 && strstr(said, "it stays") != nullptr);
 assert(after("DisplayBrightnessNitsNVRAM", 103) == 0 && strstr(said, "its level set before") != nullptr);       /* boot 141 */
 assert(after("DisplayBrightness", 103) == 0 && after("brightness-nits", 5) == 0);
 assert(panel.asked == 2);
 puts("backlight: withdrawn only when it can be why backboardd ended PASS");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    source, exe = Path(d) / "t.cpp", Path(d) / ("t.exe" if sys.platform == "win32" else "t")
    source.write_text(HEAD + state + function("IOReturn\nAppleARMBacklight::setProperties(") +
                      function('extern "C" void\nb2l_backlight_backboardd_ended(') + TEST, encoding="utf-8")
    subprocess.run(["clang++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-format", str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
