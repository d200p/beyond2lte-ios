#!/usr/bin/env python3
"""Round 116 (boot 115): the GPU address range of Mesa's buffer objects.

Boot 115 ran out of it: backboardd held 813-860 MB in 2300 objects, 223 MB of
surfaces were imported, and the 1.5 GiB window had no hole for a 7 MB texture
(more than 8800 creates refused, the animations drew with textures missing).
B2LMali.cpp now has a second window after the surfaces' slots for data objects
and imports. This test compiles the allocator as it is in B2LMali.cpp
(b2l_bo_page_va, b2l_bo_va_page, boReserve, boReserveIn, boRelease) and checks:

- page numbers and GPU addresses, both windows, both ways;
- round 125 (boot 124: Weather was the eighth client and its tiler heap found
  no 128 MiB of addresses in the first window): a data object larger than
  B2L_RT_BO_SMALL goes to the second window first and to the first only when
  the second has no room; a small one and a tiler heap go to the first, and to
  the second when the first is full; code never leaves the first;
- eight clients' heaps and a wallpaper's worth of large textures fit, where
  the rule of round 116 refuses the last heaps;
- 2 MiB alignment of large objects and the 16 MiB rule of code objects hold
  in both windows;
- a churn like boot 115's (sizes from 16 KB to 12 MB, up to the 2560 MiB
  limit) has no refusal, where the first window alone refuses;
- the page tables (B2L_RT_TABLES of them) hold both windows mapped whole.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "xnu-overlay/iokit/Kernel/arm"
source = (CORE / "B2LMali.cpp").read_text(encoding="utf-8")


def cut(start, end_marker="\n}\n"):
    at = source.index(start)
    end = source.index(end_marker, at) + len(end_marker)
    return source[at:end]


defines = "\n".join(line for line in source.splitlines() if re.match(r"#define B2L_RT_\w+\s", line))
helpers = source[source.index("static_assert(B2L_RT_BO_HIGH_VA"):]
helpers = helpers[:helpers.index("\n}\n", helpers.index("b2l_bo_va_page(uint64_t va)")) + 3]
functions = (cut("bool\nB2LMali::boReserve(") + cut("bool\nB2LMali::boReserveIn(") +
             cut("void\nB2LMali::boRelease("))
functions = functions.replace("bool\nB2LMali::", "static bool\n").replace("void\nB2LMali::", "static void\n")

# Every place that turns a page number into an address uses the helpers.
assert "B2L_RT_BO_VA + (first << 12)" not in source and "(bo->va - B2L_RT_BO_VA) >> 12" not in source
assert source.count("uint64_t base = b2l_bo_page_va(first);") == 2
assert "boRelease(b2l_bo_va_page(bo->va), bo->bytes >> 12);" in source
assert ("boReserve(bytes >> 12, exec ? B2L_RT_BO_KIND_CODE : heap ? B2L_RT_BO_KIND_HEAP : B2L_RT_BO_KIND_DATA,"
        in source)
assert "boReserve(bytes >> 12, B2L_RT_BO_KIND_DATA, &first)" in source
# one object is never most of the memory (boot 124: 1472 MiB asked at every picture)
assert 'boRefused(owner, bytes, flags, "more than one object may be");' in source
assert source.index("bytes > B2L_RT_BO_ONE") < source.index("boReserve(bytes >> 12, exec ?")
assert "an import: no free GPU address range" in source

TEST = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_mali_core.h"
#define static_assert _Static_assert
#define b2l_diag_record printf
''' + defines + "\n" + helpers + r'''
static uint64_t *boPages, boHighObjects, boHighBytes, boHighForced, boHighHeaps;
#define CODE B2L_RT_BO_KIND_CODE
#define HEAP B2L_RT_BO_KIND_HEAP
#define DATA B2L_RT_BO_KIND_DATA
static struct { unsigned used, capacity; } pt = { 0, 3072 };
static bool boReserveIn(uint64_t pages, bool exec, uint64_t from, uint64_t to, uint64_t *first);
''' + functions + r'''
static uint64_t rng = 115;
static uint64_t next_rand(void) { rng = rng * 6364136223846793005ull + 1442695040888963407ull; return rng >> 33; }

/* Sizes like backboardd's in boot 115: many small buffers, textures of 1-4 MB,
 * whole-screen ones (1179 x 2556 x 4 = 11.5 MB, 7104 KB), rounded to 16 KiB. */
static uint64_t pick_pages(void)
{
	uint64_t r = next_rand() % 100, bytes;
	if (r < 60) {
		bytes = 16384 + (next_rand() % 16) * 16384;
	} else if (r < 90) {
		bytes = (1 + next_rand() % 4) << 20;
	} else {
		static const uint64_t big[4] = { 7104u << 10, 1179u * 2556u * 4u, 1216u * 2560u * 4u, 1179u * 1536u * 4u };
		bytes = big[next_rand() % 4];
	}
	bytes = (bytes + 16383) & ~16383ull;
	return bytes >> 12;
}

#define MAXOBJ 12288
static uint64_t obj_first[MAXOBJ], obj_pages[MAXOBJ];
static unsigned nobj;

/* Up to the resident limit, then frees and makes again; refusals counted.
 * `high` false: the first window alone, as before round 116. */
static unsigned churn(bool high, unsigned rounds, uint64_t *most)
{
	uint64_t resident = 0;
	unsigned refused = 0;
	memset(boPages, 0, B2L_RT_BO_PAGES / 8);
	nobj = 0;
	*most = 0;
	for (unsigned i = 0; i < rounds; i++) {
		/* free some at random when near the limit or the handle count */
		while (nobj > 0 && (resident > (B2L_RT_BO_LIMIT * 9) / 10 || nobj >= MAXOBJ - 1 || next_rand() % 3 == 0)) {
			unsigned k = (unsigned)(next_rand() % nobj);
			boRelease(obj_first[k], obj_pages[k]);
			resident -= obj_pages[k] << 12;
			obj_first[k] = obj_first[nobj - 1];
			obj_pages[k] = obj_pages[nobj - 1];
			nobj--;
			if (next_rand() % 2) {
				break;
			}
		}
		uint64_t pages = pick_pages(), first = 0;
		if (resident + (pages << 12) > B2L_RT_BO_LIMIT) {
			continue;
		}
		if (high ? !boReserve(pages, DATA, &first) : !boReserveIn(pages, false, 0, B2L_RT_BO_LOW_PAGES, &first)) {
			refused++;
			continue;
		}
		uint64_t va = b2l_bo_page_va(first);
		assert(pages < 512 || (va & 0x1fffff) == 0);
		assert(b2l_bo_va_page(va) == first);
		assert(first + pages <= B2L_RT_BO_LOW_PAGES || first >= B2L_RT_BO_LOW_PAGES);   /* never across windows */
		obj_first[nobj] = first;
		obj_pages[nobj++] = pages;
		resident += pages << 12;
		if (resident > *most) {
			*most = resident;
		}
	}
	return refused;
}

int main(void)
{
	boPages = malloc(B2L_RT_BO_PAGES / 8);
	assert(boPages != NULL);
	memset(boPages, 0, B2L_RT_BO_PAGES / 8);

	/* addresses */
	assert(b2l_bo_page_va(0) == B2L_RT_BO_VA);
	assert(b2l_bo_page_va(B2L_RT_BO_LOW_PAGES - 1) == B2L_RT_BO_END - 4096);
	assert(b2l_bo_page_va(B2L_RT_BO_LOW_PAGES) == B2L_RT_BO_HIGH_VA);
	assert(b2l_bo_page_va(B2L_RT_BO_PAGES - 1) == B2L_RT_BO_HIGH_END - 4096);
	for (uint64_t p = 0; p < B2L_RT_BO_PAGES; p += 4093) {
		assert(b2l_bo_va_page(b2l_bo_page_va(p)) == p);
	}
	assert(B2L_RT_BO_HIGH_VA >= B2L_RT_SURFACE_VA + ((uint64_t)B2L_RT_SLOTS << B2L_RT_SLOT_LOG2));
	assert(B2L_RT_BO_HIGH_END <= (1ull << 48));

	/* small data, heaps and code: the first window first */
	const uint64_t small = B2L_RT_BO_SMALL >> 12, high_pages = B2L_RT_BO_PAGES - B2L_RT_BO_LOW_PAGES;
	uint64_t first = 0, low_first = 0;
	assert(boReserve(1, DATA, &low_first) && low_first == 0 && boHighObjects == 0);
	assert(boReserve(small, DATA, &first) && first == 1 && boHighObjects == 0);
	assert(boReserve(32768, HEAP, &first) && first == 512 && boHighObjects == 0);   /* 128 MiB, on 2 MiB */
	assert(boReserve(16, CODE, &first) && first == 1 + small && boHighObjects == 0);
	/* large data: the second window first */
	assert(boReserve(small + 1, DATA, &first) && first == B2L_RT_BO_LOW_PAGES && boHighObjects == 1);
	assert(b2l_bo_page_va(first) == B2L_RT_BO_HIGH_VA && boHighForced == 0);
	assert(boReserve(1776, DATA, &first) && (b2l_bo_page_va(first) & 0x1fffff) == 0);   /* 7104 KB */
	assert(first >= B2L_RT_BO_LOW_PAGES && boHighObjects == 2 && boHighForced == 0);

	/* the first window full: small data and a heap go to the second, code nowhere */
	memset(boPages, 0, B2L_RT_BO_PAGES / 8);
	boHighObjects = boHighBytes = 0;
	assert(boReserveIn(B2L_RT_BO_LOW_PAGES, false, 0, B2L_RT_BO_LOW_PAGES, &first) && first == 0);
	assert(!boReserve(1, CODE, &first));
	assert(boReserve(1, DATA, &first) && first == B2L_RT_BO_LOW_PAGES && boHighForced == 1);
	assert(boReserve(32768, HEAP, &first) && first == B2L_RT_BO_LOW_PAGES + 512 && boHighForced == 2);
	assert(boHighHeaps == 1 && boHighObjects == 2);
	boRelease(4096, 512);                                  /* a hole in the first window: used again first */
	assert(boReserve(300, HEAP, &first) && first == 4096 && boHighObjects == 2);
	assert(boReserve(1, CODE, &first) && first == 4396);
	assert(boReserve(1, DATA, &first) && first == 4397 && boHighForced == 2);

	/* the second window full: large data goes to the first, and is refused when neither has room */
	memset(boPages, 0, B2L_RT_BO_PAGES / 8);
	assert(boReserveIn(high_pages, false, B2L_RT_BO_LOW_PAGES, B2L_RT_BO_PAGES, &first));
	assert(boReserve(2048, DATA, &first) && first == 0);
	assert(!boReserve(high_pages + 1, DATA, &first));
	assert(!boReserve(B2L_RT_BO_LOW_PAGES, DATA, &first));
	printf("windows: large data in the second first, small data and heaps in the first first, "
	    "code in the first only: ok\n");

	/*
	 * Boot 124: eight clients, each with a tiler heap of 128 MiB of addresses,
	 * while the wallpapers and Maps hold large textures (1.1 GiB of them here).
	 * By the rule of round 116 (everything to the first window first) the
	 * textures fill the first window and the last heaps find no room there.
	 */
	memset(boPages, 0, B2L_RT_BO_PAGES / 8);
	boHighObjects = boHighBytes = boHighForced = boHighHeaps = 0;
	unsigned old_refused = 0;
	for (unsigned client = 0; client < 8; client++) {
		for (unsigned i = 0; i < 12; i++) {               /* 12 whole-screen textures of 11.5 MiB */
			uint64_t pages = (1179ull * 2556 * 4 + 16383) >> 14 << 2;
			if (!boReserveIn(pages, false, 0, B2L_RT_BO_LOW_PAGES, &first)) {
				assert(boReserveIn(pages, false, B2L_RT_BO_LOW_PAGES, B2L_RT_BO_PAGES, &first));
			}
		}
		old_refused += !boReserveIn(32768, false, 0, B2L_RT_BO_LOW_PAGES, &first);
	}
	memset(boPages, 0, B2L_RT_BO_PAGES / 8);
	for (unsigned client = 0; client < 8; client++) {
		for (unsigned i = 0; i < 12; i++) {
			assert(boReserve((1179ull * 2556 * 4 + 16383) >> 14 << 2, DATA, &first));
			assert(first >= B2L_RT_BO_LOW_PAGES);
		}
		assert(boReserve(32768, HEAP, &first) && first < B2L_RT_BO_LOW_PAGES);
		assert(boReserve(64, CODE, &first) && first < B2L_RT_BO_LOW_PAGES);
	}
	/* and four more clients than boot 124 had: 1.5 GiB holds eleven heaps, the twelfth goes high */
	for (unsigned client = 8; client < 12; client++) {
		assert(boReserve(32768, HEAP, &first));
	}
	printf("eight clients with their textures: the rule of round 116 refuses %u heaps, this one none "
	    "(%llu heaps in the second window)\n", old_refused, (unsigned long long)boHighHeaps);
	assert(old_refused > 0 && boHighForced == boHighHeaps && boHighHeaps <= 1);

	/* code objects never cross 16 MiB, in a fresh range */
	memset(boPages, 0, B2L_RT_BO_PAGES / 8);
	for (unsigned i = 0; i < 300; i++) {
		uint64_t pages = 1 + next_rand() % 3000;
		if (!boReserve(pages, CODE, &first)) {
			break;
		}
		assert(first + pages <= B2L_RT_BO_LOW_PAGES);
		assert(first / B2L_RT_BO_CODE_PAGES == (first + pages - 1) / B2L_RT_BO_CODE_PAGES);
	}
	printf("code objects inside 16 MiB: ok\n");

	/* boot 115's churn: one window refuses, two do not */
	uint64_t most_one = 0, most_two = 0;
	rng = 115;
	unsigned one = churn(false, 60000, &most_one);
	rng = 115;
	unsigned two = churn(true, 60000, &most_two);
	printf("churn to %llu MiB: first window alone %u refusals (most %llu MiB), both windows %u (most %llu MiB)\n",
	    (unsigned long long)(B2L_RT_BO_LIMIT >> 20), one, (unsigned long long)(most_one >> 20), two,
	    (unsigned long long)(most_two >> 20));
	assert(one > 0 && two == 0 && most_two > (B2L_RT_BO_LIMIT * 8) / 10);

	/* the page tables hold both windows mapped whole, with room left for the rest */
	const unsigned tables = B2L_RT_TABLES;
	uint64_t *mem = malloc((size_t)tables * 4096);
	assert(mem != NULL);
	memset(mem, 0, (size_t)tables * 4096);
	struct b2l_mali_pt t;
	assert(b2l_mali_pt_init(&t, mem, 0x880000000ull, tables));
	for (uint64_t p = 0; p < B2L_RT_BO_PAGES; p++) {
		assert(b2l_mali_pt_map(&t, b2l_bo_page_va(p), 0x900000000ull + (p << 12)));
	}
	printf("page tables: both windows (%llu MiB) in %u of %u tables\n",
	    (unsigned long long)((B2L_RT_BO_PAGES << 12) >> 20), t.used, t.capacity);
	assert(t.used + 128 < t.capacity);
	free(mem);
	free(boPages);
	printf("PASS\n");
	return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / "mali_bo_range_test.c"
    src.write_text(TEST, encoding="utf-8")
    exe = Path(tmp) / "mali_bo_range_test"
    subprocess.run(["clang", "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(CORE), str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
    print(run.stdout, end="")
    assert run.returncode == 0 and run.stdout.strip().endswith("PASS"), run.stdout + run.stderr[-1500:]
print("mali BO range tests passed")
