#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: what was taken up after the Scion project in the kernel. The watch over a shutdown that stops half way (B2LPower.cpp), the walk
along a waiting thread's stack (b2l_task_dump.h), the Wi-Fi settings an installed app may not touch (b2l_sandbox.c), the last light for whoever
asks (B2LHIDSensors.h): their own code on a made-up kernel. And patch 0114's four places."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
def text(p): return (ROOT / p).read_text(encoding='utf-8')
POWER, DUMP = text('xnu-overlay/iokit/Kernel/arm/B2LPower.cpp'), text('xnu-overlay/osfmk/arm64/b2l_task_dump.h')
BOX, HID, WIFI = text('xnu-overlay/bsd/kern/b2l_sandbox.c'), text('xnu-overlay/iokit/Kernel/arm/hid/B2LHIDSensors.h'), text('xnu-overlay/bsd/net/b2l_hakios_apple80211.c')
def cut(s, a, b='\n}\n'): i = s.index(a); return s[i:s.index(b, i) + len(b)]
late = cut(POWER, 'static void\nshutdown_late_thread(')
walk = cut(DUMP, '#define B2L_KSTACK_FRAMES', '};\n') + cut(DUMP, 'static void\nb2l_kstack_of(')
refuse = cut(BOX, 'bool\nb2l_fence_refuses_setting(')
ask = cut(HID, 'IOHIDEvent *\nB2LHIDSensor::copyMatchingEvent(').replace('B2LHIDSensor::', '')
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#undef __unused          /* a Mac has its own */
#define __unused __attribute__((unused))
#define B2L_RECOVERY_MOST_S 45
#define B2L_RECOVERY_SAVE_S 8
#define RB_HALT 8
enum { kPEHaltCPU = 1, kPERestartCPU = 2 };
typedef int wait_result_t; typedef struct thread *thread_t;
static volatile bool b2l_power_to_recovery, b2l_power_ending;
static unsigned now_s, ends_at, looked_at, saved_at, ended_with, over; static thread_t b2l_shutdown_who;
static void IOSleep(unsigned ms) { now_s += ms / 1000; if (now_s >= ends_at) b2l_power_ending = true; }
static void b2l_diag_record(const char *, ...) {}
static void b2l_shutdown_look(thread_t) { looked_at = now_s; }
static void b2l_power_save_now() { saved_at = now_s; }
static bool b2l_power_halt_restart(unsigned type) { ended_with = type; return true; }
static thread_t current_thread() { return nullptr; } static void thread_terminate(thread_t) { over++; }
''' + late + r'''
#define bzero(p, n) memset(p, 0, n)
typedef uint64_t vm_offset_t; typedef uint64_t vm_size_t;
struct arm_kernel_saved_state_t { uint64_t x[10], fp, lr, sp; };
struct thread { uint64_t thread_id, wait_event, continuation; int state; vm_offset_t kernel_stack; struct { void *kstackptr; } machine; };
#define VM_KERNEL_ADDRHIDE(x) (x)
#define VM_KERNEL_UNSLIDE(x) ((x) - 0x1000)
#define VM_KERNEL_STRIP_PTR(x) ((x) & 0x0000ffffffffffffull)
static uint64_t stack[512]; static const uint64_t kernel_stack_size = sizeof(stack);
static vm_size_t ml_nofault_copy(vm_offset_t from, vm_offset_t to, vm_size_t n) { assert(from >= (vm_offset_t)stack && from + n <= (vm_offset_t)stack + sizeof(stack)); memcpy((void *)to, (void *)from, n); return n; }
''' + walk + r'''
typedef int *kauth_cred_t; enum b2l_fence_kind { NONE, APP, WEB }; enum { B2L_FENCE_DRIVERS };
static int who, refs, said;
static kauth_cred_t kauth_cred_get_with_ref() { refs++; return &who; } static void kauth_cred_unref(kauth_cred_t *c) { refs--; *c = nullptr; }
static b2l_fence_kind b2l_fence_kind_of(kauth_cred_t c) { return (b2l_fence_kind)*c; } static bool b2l_fence_inside(b2l_fence_kind k) { return k != NONE; }
static void b2l_fence_say(int, b2l_fence_kind, const char *, const char *, const char *) { said++; }
''' + refuse + r'''
typedef unsigned IOHIDEventType; struct IOHIDEvent { int n; };
struct OSNumber { uint32_t v; uint32_t unsigned32BitValue() { return v; } };
struct OSDictionary { OSNumber *type; OSNumber *getObject(const char *k) { assert(!strcmp(k, "EventType")); return type; } };
#define OSDynamicCast(t, x) (x)
static const struct { IOHIDEventType type; } b2l_hid_sensor_kinds[] = { { 13 }, { 12 } };
static bool fAnswers; static int fKind = 1; static IOHIDEvent last = { 7 };
static IOHIDEvent *copyEvent(IOHIDEventType t) { assert(t == 12); return &last; }
''' + ask + r'''
static void one(unsigned ends, bool recovery, unsigned howto, unsigned look, unsigned save, unsigned with) {
	now_s = looked_at = saved_at = ended_with = over = 0; ends_at = ends; b2l_power_ending = false; b2l_power_to_recovery = recovery;
	shutdown_late_thread((void *)(uintptr_t)howto, 0);
	assert(looked_at == look && saved_at == save && ended_with == with && over == 1);
}
int main() {
	one(12, false, 0, 0, 0, 0);                     /* it came to its end: nobody looks, nobody saves */
	one(43, false, 0, 42, 0, 0); one(50, false, 0, 42, 45, 0);     /* late, and by itself all the same */
	one(9999, false, 0, 42, 45, kPERestartCPU); one(9999, false, RB_HALT, 42, 45, kPEHaltCPU);
	one(9999, true, 0, 42, 0, 0);                   /* recovery's own thread ends it */
	/* a stack of four frames, then ends that lead nowhere */
	thread t{}; t.thread_id = 5; t.state = 1; t.kernel_stack = (vm_offset_t)stack; t.continuation = 0xffff000000009000ull;
	auto *saved = (arm_kernel_saved_state_t *)&stack[400]; t.machine.kstackptr = saved; saved->lr = 0xffff000000002000ull;
	for (unsigned i = 0; i < 3; i++) { stack[100 + 20 * i] = (uint64_t)&stack[120 + 20 * i]; stack[101 + 20 * i] = 0x3000 + 0x1000 * i; }
	stack[160] = 0; stack[161] = 0x6000; saved->fp = (uint64_t)&stack[100];
	b2l_kstack k; b2l_kstack_of(&t, &k);
	assert(k.id == 5 && k.cont == 0x8000 && k.depth == 5 && k.at[0] == 0x1000 && k.at[1] == 0x2000 && k.at[2] == 0x3000 && k.at[3] == 0x4000 && k.at[4] == 0x5000);
	stack[140] = (uint64_t)&stack[100]; b2l_kstack_of(&t, &k); assert(k.depth == 4);        /* back to where it was */
	stack[140] = (uint64_t)&stack[511]; b2l_kstack_of(&t, &k); assert(k.depth == 4);        /* half outside */
	for (unsigned i = 0; i < 100; i++) { stack[2 * i] = (uint64_t)&stack[2 * i + 2]; stack[2 * i + 1] = 0x1000; }
	saved->fp = (uint64_t)&stack[0]; b2l_kstack_of(&t, &k); assert(k.depth == B2L_KSTACK_FRAMES);
	t.kernel_stack = 0; b2l_kstack_of(&t, &k); assert(k.depth == 0 && k.cont == 0x8000);
	who = NONE; assert(!b2l_fence_refuses_setting("Wi-Fi") && said == 0); who = APP; assert(b2l_fence_refuses_setting("Wi-Fi") && said == 1); who = WEB; assert(b2l_fence_refuses_setting("Wi-Fi") && refs == 0);
	OSNumber twelve; twelve.v = 12; OSNumber other; other.v = 13; OSDictionary d{ &twelve }, e{ &other }, none{ nullptr };
	assert(copyMatchingEvent(&d) == nullptr); fAnswers = true;
	assert(copyMatchingEvent(&d) == &last && copyMatchingEvent(nullptr) == &last && copyMatchingEvent(&none) == &last && copyMatchingEvent(&e) == nullptr);
	printf("after scion: PASS\n");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    (Path(d) / 't.cpp').write_text(SRC, encoding='utf-8')
    subprocess.run(['c++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', str(Path(d) / 't.cpp'), '-o', str(Path(d) / 't')], check=True)
    subprocess.run([str(Path(d) / 't')], check=True, timeout=30)
# only settings, before anything is done with them; the locks of a kernel that is stuck are only tried
ioctl = cut(WIFI, 'errno_t\nhakios_apple80211_ioctl(')
assert ioctl.index('if (is_set && b2l_fence_refuses_setting("Wi-Fi")) {\n\t\treturn EPERM;') < ioctl.index('set(request, what')
look = cut(DUMP, 'void\nb2l_shutdown_look(')
assert 'lck_mtx_try_lock(&tasks_threads_lock)' in look and 'task_lock_try(task)' in look and 'lck_mtx_lock(' not in look and ' task_lock(' not in look
halt = cut(POWER, 'b2l_power_halt_restart(unsigned int type)\n{')
assert halt.index('if (first && ml_get_interrupts_enabled())') < halt.index('b2l_power_ending = true;') < halt.index('IODelay(B2L_POWER_LOG_DRAIN_US)')
assert 'fAnswers = keys != 0;' in HID and HID.index('fAnswers = keys') < HID.index('\tregisterService();')
patch = text('patches/0114-b2l-after-scion.patch')
added = [l[1:] for l in patch.splitlines() if l.startswith('+') and not l.startswith('+++')]
assert sum('b2l_shutdown_watch(howto);' in l for l in added) == 1 and patch.count('\n--- a/') == 4
assert patch.index('at\t\ts1e1w, x0') < patch.index('+\tisb\t\tsy') < patch.index('mrs\t\tx1, PAR_EL1')
assert 'set_thread_iotier_override(current_thread(), THROTTLE_LEVEL_TIER0);' in patch and 'MAX(cpu_blocked, (clutch_cpu_data_t)(sched_clutch_bucket_group_adjust_threshold / 100))' in patch
print('after scion, and its places: PASS')
