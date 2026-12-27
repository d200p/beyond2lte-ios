#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the refresh timer runs while a client waits for the refresh and stops when none does; it ran for ever."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
s = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp").read_text()


def function(name, kind):
    at = s.index("\n" + name + "(")
    return kind + s[at:s.index("\n}\n", at) + 3]


wants = s[s.index("\tbool wants(uint32_t type) const"):s.index("\tvoid notify(uint32_t type, const uint64_t *values, uint32_t count);\n};")]
register = function("IOMobileFramebufferUserClient::registerNotificationPort", "IOReturn")
at = s.index("\tcase kB2LFBNotifications:")
choose = s[at:s.index("\t\tbreak;\n", at) + 9].replace("proc_selfname(name, sizeof(name));", "name[0] = 0;")
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#define B2L_FB_NOTIFY_TYPES 12
#define B2L_FB_NOTIFY_VSYNC 5
#define B2L_FB_VSYNC_US 16667
#define MACH_PORT_NULL 0
#define __unused __attribute__((unused))
typedef int IOReturn; typedef unsigned UInt32; typedef unsigned mach_port_t; typedef uint64_t io_user_reference_t;
enum { kIOReturnSuccess = 0, kB2LFBNotifications = 72 };
static int locked, sent;
struct IOLock { int x; };
static void IOLockLock(IOLock *) { assert(!locked); locked = 1; }
static void IOLockUnlock(IOLock *) { assert(locked); locked = 0; }
static void IOLog(const char *, ...) {}
static void b2l_diag_record(const char *, ...) {}
static uint64_t mach_continuous_time() { return 7; }
static void releaseNotificationPort(mach_port_t) {}
struct OSObject {};
struct IOTimerEventSource { int set; void setTimeoutUS(unsigned us) { assert(us == B2L_FB_VSYNC_US && locked); set++; } };
struct AppleCLCD;
struct Arguments { uint32_t scalarInputCount; const uint64_t *scalarInput; };
struct IOMobileFramebufferUserClient {
	AppleCLCD *fFB; mach_port_t fPort[B2L_FB_NOTIFY_TYPES]; uint32_t fPortLast; io_user_reference_t fFunc[B2L_FB_NOTIFY_TYPES], fRefcon[B2L_FB_NOTIFY_TYPES];
''' + wants + r'''
	void notify(uint32_t type, const uint64_t *, uint32_t) { sent += wants(type); }
	IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon);
	void select(uint32_t selector, Arguments *args);
};
struct Clients { IOMobileFramebufferUserClient *c[2]; unsigned getCount() { return 2; } void *getObject(unsigned i) { return c[i]; } };
struct AppleCLCD : OSObject {
	IOTimerEventSource *fVsync; uint64_t fVsyncCount; bool fVsyncRuns; uint8_t *fProbe; IOLock *fLock; Clients *fClients;
	void probeTick() {}
	void vsyncStart();
	unsigned listened; void toldListen() { assert(locked); listened++; }
	static void vsyncFired(OSObject *owner, IOTimerEventSource *sender);
};
''' + function("AppleCLCD::vsyncStart", "void") + function("AppleCLCD::vsyncFired", "void") + register + r'''
void IOMobileFramebufferUserClient::select(uint32_t selector, Arguments *args)
{
	switch (selector) {
''' + choose + r'''
	}
}
static IOTimerEventSource timer; static IOLock lock_; static AppleCLCD fb;
/* the timer goes off when it is set, once */
static bool fire() { if (!timer.set) { return false; } assert(timer.set == 1); timer.set = 0; AppleCLCD::vsyncFired(&fb, &timer); return true; }
static void choose(IOMobileFramebufferUserClient *c, uint64_t function, uint64_t type)
{
	const uint64_t in[3] = { function, 9, type }; Arguments a = { 3, in };
	c->select(kB2LFBNotifications, &a);
}
int main()
{
	static IOMobileFramebufferUserClient one, two; static Clients clients = { { &one, &two } };
	one.fFB = two.fFB = &fb;
	fb.fVsync = &timer; fb.fLock = &lock_; fb.fClients = &clients;
	IOLockLock(&lock_); fb.vsyncStart(); fb.vsyncStart(); IOLockUnlock(&lock_);
	assert(timer.set == 1);                         /* set once however often it is asked for */
	assert(fire() && !fire() && sent == 0);         /* nobody there: it stops */
	/* the port and the function come in either order, and the last of them starts it */
	one.registerNotificationPort(3, 0, 0); assert(!timer.set);
	choose(&one, 0x1000, 2); assert(!timer.set);    /* another notification than the refresh */
	choose(&one, 0x1000, 5); assert(timer.set == 1);
	for (int i = 1; i <= 100; i++) { assert(fire() && sent == i); }
	choose(&two, 0x2000, 5); assert(timer.set == 1);
	two.registerNotificationPort(4, 0, 0); assert(timer.set == 1);
	assert(fire() && sent == 102);
	choose(&one, 0, 5); assert(fire() && sent == 103 && timer.set == 1);     /* the other still waits */
	choose(&two, 0, 5); assert(fire() && !fire() && sent == 103);
	choose(&two, 0x2000, 5); assert(timer.set == 1 && fire() && sent == 104);
	puts("the refresh timer: ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.cpp", Path(d) / "t"
    c.write_text(SRC)
    subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-variable", "-Wno-unused-parameter",
                    "-Wno-unused-but-set-variable", "-fsanitize=address,undefined", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
