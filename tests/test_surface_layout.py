#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Where a surface's pixels end (round 137, B2LSurface::usedBytes): what a cache clean covers when the CPU and the GPU
pass a surface to each other. It was rows times height from the surface's offset: a second plane may lie past that, and
with elements more than one pixel high it went past the end of the memory. The layout function itself runs here."""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
source = (ARM / "B2LSurface.cpp").read_text(encoding="utf-8")
layout = source[source.index("static uint32_t\nb2l_dict_u32("):source.index("/*\n * Round 130 (boot 130): YouTube in Safari")]
defines = "\n".join(re.findall(r"^#define B2L_SURFACE_(?:MAX_DIM|MAX_ALLOC|ROW_ALIGN)\s.*", source, re.M))
# nobody cleans by rows and height any more
for name in ("B2LSurface.cpp", "B2LMali.cpp"):
    text = (ARM / name).read_text(encoding="utf-8")
    assert not re.search(r"flush_dcache64\([^;]*bytesPerRow", text), name
    assert "->usedBytes, FALSE)" in text, name

HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
%s
#define B2L_SURFACE_MAX_PLANES 20
typedef int IOReturn;
enum { kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNoMemory = 2 };
static uint64_t round_page(uint64_t x) { return (x + 16383) & ~16383ull; }
struct OSObject { int kind; };
struct OSNumber : OSObject { uint32_t v; uint32_t unsigned32BitValue() const { return v; } };
struct OSDictionary : OSObject {
	const char *key[16]; OSObject *value[16]; OSNumber number[16]; unsigned n;
	OSObject *getObject(const char *k) { for (unsigned i = 0; i < n; i++) if (!strcmp(key[i], k)) return value[i]; return nullptr; }
	void put(const char *k, uint32_t v) { number[n].kind = 1; number[n].v = v; key[n] = k; value[n] = &number[n]; n++; }
	void put(const char *k, OSObject *o) { key[n] = k; value[n++] = o; }
};
struct OSArray : OSObject { OSObject *o[4]; unsigned n; unsigned getCount() const { return n; } OSObject *getObject(unsigned i) { return o[i]; } };
template <class T> struct KindOf;
template <> struct KindOf<OSNumber> { static const int k = 1; };
template <> struct KindOf<OSArray> { static const int k = 2; };
template <> struct KindOf<OSDictionary> { static const int k = 3; };
template <class T> static T *cast(OSObject *o) { return o && o->kind == KindOf<T>::k ? static_cast<T *>(o) : nullptr; }
#define OSDynamicCast(T, o) cast<T>(o)
struct b2l_surface_plane { uint32_t width, height, bytesPerRow, offset, size; uint16_t bytesPerElement; uint8_t elementWidth, elementHeight; };
struct B2LSurface {
	uint32_t width, height, bytesPerRow, offset, pixelFormat, allocSize; uint16_t bytesPerElement; uint8_t elementWidth, elementHeight;
	uint32_t cacheMode, planeCount; b2l_surface_plane planes[B2L_SURFACE_MAX_PLANES]; uint32_t usedBytes;
};
%s
static B2LSurface s;
static OSDictionary d, p0, p1;
static OSArray two;
static void size(uint32_t w, uint32_t h)
{
	memset(&s, 0, sizeof(s)); d.kind = p0.kind = p1.kind = 3; d.n = p0.n = p1.n = 0; two.kind = 2; two.n = 2; two.o[0] = &p0; two.o[1] = &p1;
	d.put("IOSurfaceWidth", w); d.put("IOSurfaceHeight", h);
}
static void inside() { assert(s.usedBytes <= s.allocSize && s.allocSize %% 16384 == 0); }
int main()
{
	/* the phone's own pictures: as before */
	size(1179, 2556); assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(s.usedBytes == 4736u * 2556);
	/* a pixel area that starts later: counted from the start of the memory */
	size(64, 64); d.put("IOSurfaceOffset", 256); assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(s.usedBytes == 256 + 256 * 64);
	/* a video of two planes whose rows are said by the first plane alone: the colour plane is part of it */
	size(854, 480); d.put("IOSurfaceBytesPerElement", 1); d.put("IOSurfaceBytesPerRow", 896); d.put("IOSurfacePlaneInfo", &two);
	p0.put("IOSurfacePlaneBytesPerRow", 896); p0.put("IOSurfacePlaneOffset", 0u); p0.put("IOSurfacePlaneSize", 896 * 480);
	p1.put("IOSurfacePlaneWidth", 427); p1.put("IOSurfacePlaneHeight", 240); p1.put("IOSurfacePlaneBytesPerElement", 2);
	p1.put("IOSurfacePlaneBytesPerRow", 896); p1.put("IOSurfacePlaneOffset", 442368); p1.put("IOSurfacePlaneSize", 896 * 240);
	assert(b2l_surface_layout(&s, &d) == 0); inside();
	assert(s.usedBytes == 442368 + 896 * 240 && s.usedBytes > s.bytesPerRow * s.height);
	/* blocks of 4 x 4: rows of blocks, not of pixels; rows times height is four times the memory */
	size(1024, 1024); d.put("IOSurfaceBytesPerElement", 16); d.put("IOSurfaceElementWidth", 4); d.put("IOSurfaceElementHeight", 4);
	assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(s.usedBytes == 4096 * 256 && s.bytesPerRow * s.height > s.allocSize);
	/* room asked beyond the pixels is not cleaned */
	size(16, 16); d.put("IOSurfaceAllocSize", 1 << 20); assert(b2l_surface_layout(&s, &d) == 0); assert(s.usedBytes == 1024 && s.allocSize == 1 << 20);
	/* no pixels: a surface of plain memory */
	size(0, 0); d.put("IOSurfaceAllocSize", 131072); assert(b2l_surface_layout(&s, &d) == 0); assert(s.usedBytes == 0 && s.allocSize == 131072);
	return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    c, exe = Path(tmp) / "t.cpp", Path(tmp) / "t"
    c.write_text(HARNESS % (defines, layout), encoding="utf-8", newline="\n")
    subprocess.run(["c++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("surface layout: the end of the pixels with one plane, two, blocks and spare room: PASS")
