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
#define bzero(p, n) memset(p, 0, n)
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
struct b2l_surface_plane { uint32_t width, height, bytesPerRow, offset, size; uint16_t bytesPerElement; uint8_t elementWidth, elementHeight; uint32_t extended[4]; };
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
/* boot 154's thumbnail of a wallpaper: 420f, 256 bytes a row, the planes' sizes as given */
static void thumbnail(uint32_t luma, uint32_t chroma)
{
	size(240, 312); d.put("IOSurfaceBytesPerElement", 1); d.put("IOSurfaceBytesPerRow", 256); d.put("IOSurfacePlaneInfo", &two);
	p0.put("IOSurfacePlaneBytesPerRow", 256); p0.put("IOSurfacePlaneOffset", 0u); p0.put("IOSurfacePlaneSize", luma);
	p1.put("IOSurfacePlaneWidth", 120); p1.put("IOSurfacePlaneHeight", 156); p1.put("IOSurfacePlaneBytesPerElement", 2);
	p1.put("IOSurfacePlaneBytesPerRow", 256); p1.put("IOSurfacePlaneOffset", 320 * 256); p1.put("IOSurfacePlaneSize", chroma);
}
static bool edges(unsigned plane, uint32_t right, uint32_t below, uint32_t left, uint32_t above)
{
	const uint32_t *e = s.planes[plane].extended;
	return e[0] == right && e[1] == below && e[2] == left && e[3] == above;
}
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
	/* one long row of numbers, as CoreML's tables are (boot 157: 21504 bytes refused); as long as a surface may be large, no longer */
	size(21504, 1); d.put("IOSurfaceBytesPerElement", 1); assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(s.usedBytes >= 21504 && s.width == 21504);
	size(64u << 20, 1); d.put("IOSurfaceBytesPerElement", 4); assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(s.usedBytes == 256u << 20);
	size((64u << 20) + 1, 1); d.put("IOSurfaceBytesPerElement", 4); assert(b2l_surface_layout(&s, &d) != 0);
	size(0xffffffffu, 1); d.put("IOSurfaceBytesPerElement", 64); assert(b2l_surface_layout(&s, &d) != 0);
	/* a picture's sides stay as they were, and so does one row of a picture in planes or in blocks */
	size(16385, 2); assert(b2l_surface_layout(&s, &d) != 0); size(1, 16385); assert(b2l_surface_layout(&s, &d) != 0); size(16384, 2); assert(b2l_surface_layout(&s, &d) == 0);
	size(21504, 1); d.put("IOSurfacePlaneInfo", &two); assert(b2l_surface_layout(&s, &d) != 0);
	size(21504, 1); d.put("IOSurfaceElementWidth", 4); assert(b2l_surface_layout(&s, &d) != 0);
	/* no pixels: a surface of plain memory */
	size(0, 0); d.put("IOSurfaceAllocSize", 131072); assert(b2l_surface_layout(&s, &d) == 0); assert(s.usedBytes == 0 && s.allocSize == 131072);

	/* round 148: the room round a picture a decoder writes whole blocks into (boot 154: 240x312 decoded as 240x320) */
	thumbnail(320 * 256, 160 * 256);
	p0.put("IOSurfacePlaneExtendedPixelsOnBottom", 8); p1.put("IOSurfacePlaneExtendedPixelsOnBottom", 4);
	assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(edges(0, 0, 8, 0, 0) && edges(1, 0, 4, 0, 0));
	assert(s.usedBytes == 320 * 256 + 160 * 256);
	/* said by nobody: none */
	thumbnail(320 * 256, 160 * 256); assert(b2l_surface_layout(&s, &d) == 0); assert(edges(0, 0, 0, 0, 0) && edges(1, 0, 0, 0, 0));
	/* to the right as far as the row goes (240 + 16 = 256), not one more */
	thumbnail(320 * 256, 160 * 256); p0.put("IOSurfacePlaneExtendedPixelsOnRight", 16); p1.put("IOSurfacePlaneExtendedPixelsOnRight", 9);
	assert(b2l_surface_layout(&s, &d) == 0); assert(edges(0, 16, 0, 0, 0) && edges(1, 0, 0, 0, 0));
	/* above and to the left: only where the plane starts late enough */
	thumbnail(320 * 256, 160 * 256); p0.put("IOSurfacePlaneExtendedPixelsOnTop", 1); p1.put("IOSurfacePlaneExtendedPixelsOnTop", 320);
	assert(b2l_surface_layout(&s, &d) == 0); assert(edges(0, 0, 0, 0, 0) && edges(1, 0, 0, 0, 320));
	thumbnail(320 * 256, 160 * 256); p0.put("IOSurfacePlaneExtendedPixelsOnLeft", 1); p1.put("IOSurfacePlaneExtendedPixelsOnLeft", 8);
	assert(b2l_surface_layout(&s, &d) == 0); assert(edges(0, 0, 0, 0, 0) && edges(1, 0, 0, 8, 0));
	/* to the end of the memory (128 KiB, 192 rows from the second plane's start), not one row past it */
	thumbnail(320 * 256, 160 * 256); p1.put("IOSurfacePlaneExtendedPixelsOnBottom", 36);
	assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(s.allocSize == 131072 && edges(1, 0, 36, 0, 0));
	thumbnail(320 * 256, 160 * 256); p1.put("IOSurfacePlaneExtendedPixelsOnBottom", 37);
	assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(edges(1, 0, 0, 0, 0));
	/* nor by numbers that would wrap in 32 bits */
	thumbnail(320 * 256, 160 * 256); p1.put("IOSurfacePlaneExtendedPixelsOnBottom", 100000); assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(edges(1, 0, 0, 0, 0));
	thumbnail(320 * 256, 160 * 256); p0.put("IOSurfacePlaneExtendedPixelsOnBottom", 0xffffffffu); p0.put("IOSurfacePlaneExtendedPixelsOnRight", 0xffffff10u);
	assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(edges(0, 0, 0, 0, 0));
	/* rows a decoder writes past what the plane's size says are cleaned as well */
	thumbnail(312 * 256, 156 * 256); d.put("IOSurfaceAllocSize", 1 << 20); p1.put("IOSurfacePlaneExtendedPixelsOnBottom", 4);
	assert(b2l_surface_layout(&s, &d) == 0); inside(); assert(edges(1, 0, 4, 0, 0) && s.usedBytes == 320 * 256 + 159 * 256 + 240);
	return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    c, exe = Path(tmp) / "t.cpp", Path(tmp) / "t"
    c.write_text(HARNESS % (defines, layout), encoding="utf-8", newline="\n")
    subprocess.run(["c++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
# the record another process reads them from (IOSurfaceClientGetExtendedPixelsOfPlane): the order above, at +0x88
assert "memcpy(out + at + 0x88, p->extended, sizeof(p->extended));" in source
print("surface layout: the end of the pixels with one plane, two, blocks and spare room, the room round a picture: PASS")
