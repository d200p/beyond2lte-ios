#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 146: where a surface's planes begin (scripts/mesa/b2l-target/b2l_surface_at.h).

The car's first picture (boot 153) had its brightness 512 pixels to the left of its colours. The header is compiled with
stand-ins for IOSurface that answer as iOS 27's does, over real memory: a picture written where the GPU is told and read
where a processor (the encoder) is told must be the same picture, for every kind of surface. The old way, a start of 0 for
plane 0, must be seen to fail."""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "scripts/mesa/b2l-target/b2l_surface_at.h"
PROGRAM = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct surface { uint8_t *memory; size_t own, at[3]; size_t planes; bool packed; } *IOSurfaceRef;
#define RTLD_DEFAULT ((void *)0)
static bool absent;

/* iOS 27.2.1's: the memory's first byte plus the surface's own offset; plus the plane's; and the offsets alone */
static void *IOSurfaceGetBaseAddress(IOSurfaceRef s) { return s->packed ? NULL : s->memory + s->own; }
static void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef s, size_t p)
{ return s->packed ? NULL : p < s->planes ? s->memory + s->at[p] : p == 0 ? s->memory + s->own : NULL; }
static size_t IOSurfaceGetPlaneCount(IOSurfaceRef s) { return s->planes; }
static size_t IOSurfaceGetOffsetOfPlane(IOSurfaceRef s, size_t p) { return p < s->planes ? s->at[p] : p == 0 ? s->own : 0; }
static void *dlsym(void *in, const char *name)
{ (void)in; return absent || strcmp(name, "IOSurfaceGetOffsetOfPlane") != 0 ? NULL : (void *)IOSurfaceGetOffsetOfPlane; }

#include "b2l_surface_at.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

int
main(int argc, char **argv)
{
	static uint8_t memory[1 << 16];
	absent = argc > 1 && strcmp(argv[1], "absent") == 0;
	struct surface car = { memory, 0, { 512, 32768 }, 2, false }, plain = { memory, 0, { 0, 4096 }, 2, false },
	    moved = { memory, 256, { 768, 8192 }, 2, false }, one = { memory, 0, { 0 }, 0, false }, one_moved = { memory, 128, { 0 }, 0, false },
	    packed = { memory, 0, { 0 }, 1, true };
	struct surface *all[] = { &car, &plain, &one, &moved, &one_moved };

	/* without the private function, the surfaces that have an offset of their own are out of reach */
	for (unsigned i = 0; i < (absent ? 3u : 5u); i++) {
		struct surface *s = all[i];
		CHECK(b2l_surface_start(s) == memory);
		for (uint32_t p = 0; p < (s->planes != 0 ? s->planes : 1); p++) {
			const uint8_t *encoder = s->planes != 0 ? IOSurfaceGetBaseAddressOfPlane(s, p) : IOSurfaceGetBaseAddress(s);
			memset(memory, 0, sizeof(memory));
			memory[b2l_plane_at(s, p)] = 0x5a;              /* what the GPU draws first */
			CHECK(encoder[0] == 0x5a);
			CHECK(b2l_surface_start(s) + b2l_plane_at(s, p) == encoder);
		}
	}
	CHECK(b2l_plane_at(&car, 0) == 512 && b2l_plane_at(&car, 1) == 32768);
	CHECK(b2l_surface_start(&packed) == NULL);
	puts("ok");
	return 0;
}
'''


def main():
    header = HEADER.read_text(encoding="utf-8")
    mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
    eagl = (ROOT / "scripts/mesa/b2l-target/b2l_eagl.c").read_text(encoding="utf-8")
    for name, text in (("b2l_mtl.c", mtl), ("b2l_eagl.c", eagl)):
        assert '#include "b2l_surface_at.h"' in text, name
        assert "const size_t offset = b2l_plane_at(surface, plane);" in text, name
        assert not re.search(r"size_t offset = 0;\s*if \(plane > 0\)", text), name + ": plane 0 taken to begin at 0"
    assert "IOSurfaceGetBaseAddress(s->surface)" not in mtl, "a shadow's pointer starts from the memory's first byte"
    assert "b2l_surface_at.h" in (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text(encoding="utf-8")
    old = header.replace("\t\treturn at(surface, plane);", "\t\treturn plane != 0 ? at(surface, plane) : 0;")
    assert old != header
    with tempfile.TemporaryDirectory() as folder:
        for name, text, runs in (("now", header, ("", "absent")), ("old", old, ("",))):
            place = Path(folder, name)
            place.mkdir()
            (place / "b2l_surface_at.h").write_text(text, encoding="utf-8")
            (place / "test.c").write_text(PROGRAM, encoding="utf-8")
            program = place / "test.exe"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(place), str(place / "test.c"), "-o", str(program)],
                           check=True)
            for how in runs:
                r = subprocess.run([str(program)] + ([how] if how else []), capture_output=True, text=True)
                assert (r.returncode == 0) == (name == "now"), (name, how, r.stdout, r.stderr)
    print("surface planes: written where they are read, and the start of 0 is seen: PASS")


main()
