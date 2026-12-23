#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: two processes at one IOSurface at the same moment. The use word that IOSurfaceIsInUse reads ends at what the
processes hold, wherever the second one comes in; a CPU reader that comes while another still drops the stale lines
drops them itself."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
s = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LSurface.cpp").read_text()


def function(name):
    at = s.index("\n" + name + "(")
    at = s.rindex("\n\n", 0, at)
    at = s.rindex("*/", at, s.index("\n" + name + "(")) + 2 if "*/" in s[at:s.index("\n" + name + "(")] else at
    return s[at:s.index("\n}\n", s.index("\n" + name + "(")) + 3]


SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#define FALSE 0
#define B2L_SURFACE_STATE_USE 0x18
typedef int32_t SInt32; typedef uint32_t UInt32; typedef uint64_t addr64_t;
static void (*between)(void); static int point, at_point;
/* any atomic step of the first caller may be followed by the whole of the second */
static void step() { if (between && point++ == at_point) { void (*run)(void) = between; between = nullptr; run(); } }
static SInt32 OSAddAtomic(SInt32 n, volatile SInt32 *a) { SInt32 v = __atomic_fetch_add(a, n, __ATOMIC_SEQ_CST); step(); return v; }
static bool OSCompareAndSwap(UInt32 o, UInt32 n, volatile UInt32 *a) { bool b = __atomic_compare_exchange_n(a, &o, n, false, 5, 5); step(); return b; }
struct IOBufferMemoryDescriptor { uint8_t bytes[64]; void *getBytesNoCopy() { return bytes; } };
struct B2LSurface {
	volatile SInt32 useCount, useCategory[2]; volatile UInt32 gpuWrites, gpuDropped, gpuWritten; IOBufferMemoryDescriptor *state; uint32_t usedBytes; uintptr_t at;
	uintptr_t kernelAddress() { return at; }
};
static int flushes, flushing; static bool stale;
static void flush_dcache64(addr64_t, unsigned, int) { flushes++; flushing++; step(); flushing--; stale = false; }
''' + "".join(function(n) for n in (["b2l_surface_use_publish"] if "\nb2l_surface_use_publish(" in s else []) +
              ["b2l_surface_use_add", "b2l_surface_gpu_wrote", "b2l_surface_cpu_access"]) + r'''
alignas(8) static IOBufferMemoryDescriptor page; static B2LSurface x;
static uint64_t word() { uint64_t v; memcpy(&v, page.bytes + B2L_SURFACE_STATE_USE, 8); return v; }
static void otherLetsGo() { b2l_surface_use_add(&x, 0, -1); }
static void otherTakes() { b2l_surface_use_add(&x, 1, 1); }
static void otherReads() { b2l_surface_cpu_access(&x); assert(!stale); }
static void gpuAgain() { stale = true; b2l_surface_gpu_wrote(&x); }
int main()
{
	x.state = &page; x.at = 0x1000; x.usedBytes = 4096;
	for (at_point = 0; at_point < 4; at_point++) {
		b2l_surface_use_add(&x, 0, 1); b2l_surface_use_add(&x, 0, 1);
		assert(word() == 2);
		point = 0; between = otherLetsGo;
		b2l_surface_use_add(&x, 0, -1);
		if (between) { between = nullptr; otherLetsGo(); }
		assert(word() == 0 && x.useCount == 0);          /* nobody holds it */
		point = 0; between = otherTakes;
		b2l_surface_use_add(&x, 0, 1);
		if (between) { between = nullptr; otherTakes(); }
		assert(word() == ((uint64_t)1 << 32 | 1));       /* each category its own half */
		b2l_surface_use_add(&x, 0, -1); b2l_surface_use_add(&x, 1, -1);
		assert(word() == 0);
	}
	/* once per GPU write, and not at all without one */
	b2l_surface_cpu_access(&x); b2l_surface_cpu_access(nullptr); assert(flushes == 0);
	stale = true; b2l_surface_gpu_wrote(&x); b2l_surface_gpu_wrote(&x);
	b2l_surface_cpu_access(&x); b2l_surface_cpu_access(&x); assert(flushes == 1 && !stale);
	/* a second reader while the first is at it */
	for (at_point = 0; at_point < 3; at_point++) {
		stale = true; b2l_surface_gpu_wrote(&x);
		point = 0; between = otherReads;
		b2l_surface_cpu_access(&x);
		between = nullptr; flushes = 0;
		b2l_surface_cpu_access(&x); assert(flushes == 0);
	}
	/* the GPU writes again while the lines are dropped: they are dropped once more */
	stale = true; b2l_surface_gpu_wrote(&x); at_point = 0; point = 0; between = gpuAgain;
	b2l_surface_cpu_access(&x); flushes = 0; stale = true;
	b2l_surface_cpu_access(&x); assert(flushes == 1 && !stale);
	/* without a mapping nothing is said to be done */
	x.at = 0; stale = true; b2l_surface_gpu_wrote(&x); b2l_surface_cpu_access(&x); x.at = 0x1000;
	b2l_surface_cpu_access(&x); assert(!stale);
	puts("two at one surface: ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.cpp", Path(d) / "t"
    c.write_text(SRC)
    subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
