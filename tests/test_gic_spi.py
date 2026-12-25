#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 136: the interrupts of the chip's devices (xnu-overlay/pexpert/arm/b2l_gic_spi.h) on a model of the GIC's
distributor, and where patch 0084 puts them: in the vector, before the panic about an interrupt nobody knows."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
patch = (ROOT / "patches/0084-b2l-device-interrupts.patch").read_text()
assert '+#include "b2l_gic_spi.h"' in patch and "+		} else if (!b2l_spi_handle(intid)) {" in patch
prepare = (ROOT / "scripts/prepare-xnu.sh").read_text()
assert prepare.index("0083-b2l-necp-signing-identifier.patch") < prepare.index("0084-b2l-device-interrupts.patch")
mali = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text()
assert "#define B2L_GPU_IRQ_JOB         320u" in mali and "#define B2L_GPU_IRQ_MMU         319u" in mali
SRC = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t vm_offset_t;
typedef int kern_return_t;
enum { KERN_SUCCESS = 0, KERN_INVALID_ARGUMENT = 4, KERN_FAILURE = 5, KERN_RESOURCE_SHORTAGE = 6, KERN_NAME_EXISTS = 13 };
#define DSB_SY 15
#define __builtin_arm_dsb(x) ((void)(x))
static uint32_t dist[0x1000 / 4], enabled[32], secure[32];
static vm_offset_t b2l_gicd;
#define MAX_CPUS 8
static unsigned b2l_gic_targets[8];
static uint32_t b2l_gic_read(vm_offset_t base, unsigned offset)
{
	assert(base == (vm_offset_t)dist && offset < 0x1000 && offset % 4 == 0);
	if (offset >= 0x100 && offset < 0x180) return enabled[(offset - 0x100) / 4];
	return dist[offset / 4];
}
static void b2l_gic_write(vm_offset_t base, unsigned offset, uint32_t value)
{
	assert(base == (vm_offset_t)dist && offset < 0x1000 && offset % 4 == 0);
	if (offset >= 0x100 && offset < 0x180) { enabled[(offset - 0x100) / 4] |= value & ~secure[(offset - 0x100) / 4]; return; }
	if (offset >= 0x180 && offset < 0x200) { enabled[(offset - 0x180) / 4] &= ~value; return; }
	dist[offset / 4] = value;
}
#include "b2l_gic_spi.h"
static int asked, calls;
static unsigned last;
static int handler(void *context, unsigned intid) { assert(context == &calls); calls++; last = intid; return asked; }
static bool on(unsigned i) { return enabled[i / 32] >> (i % 32) & 1; }
int main(void)
{
	bool off = true;
	/* not before the controller is mapped and the boot processor known */
	assert(b2l_spi_attach(320, handler, &calls) == KERN_INVALID_ARGUMENT);
	b2l_gicd = (vm_offset_t)dist;
	assert(b2l_spi_attach(320, handler, &calls) == KERN_INVALID_ARGUMENT);
	b2l_gic_targets[0] = 1;
	dist[1] = 14;           /* 480 lines, as the phone's: 15 words */
	memset((uint8_t *)dist + 0x400, 0x11, 0x400);
	memset((uint8_t *)dist + 0x800, 0xff, 0x400);
	memset((uint8_t *)dist + 0xc00, 0xaa, 0x100);
	for (unsigned i = 0; i < 32; i++) assert(b2l_spi_attach(i, handler, &calls) == KERN_INVALID_ARGUMENT);
	assert(b2l_spi_attach(480, handler, &calls) == KERN_INVALID_ARGUMENT);
	assert(b2l_spi_attach(1020, handler, &calls) == KERN_INVALID_ARGUMENT);
	assert(b2l_spi_attach(320, NULL, &calls) == KERN_INVALID_ARGUMENT);
	assert(b2l_spi_attach(320, handler, &calls) == KERN_SUCCESS && on(320) && !on(319) && !on(321));
	/* level, the timer's priority, the boot processor: that line's and no other's */
	assert(((uint8_t *)dist)[0x400 + 320] == 0xa0 && ((uint8_t *)dist)[0x400 + 321] == 0x11 && ((uint8_t *)dist)[0x400 + 319] == 0x11);
	assert(((uint8_t *)dist)[0x800 + 320] == 1 && ((uint8_t *)dist)[0x800 + 321] == 0xff);
	assert(dist[(0xc00 + 4 * (320 / 16)) / 4] == 0xaaaaaaa8u);
	assert(b2l_spi_attach(320, handler, &calls) == KERN_NAME_EXISTS);
	/* the vector: its own and the special numbers are not for here */
	assert(!b2l_spi_handle(1) && !b2l_spi_handle(27) && !b2l_spi_handle(31) && !b2l_spi_handle(1020) && !b2l_spi_handle(1023) && calls == 0);
	asked = 1;
	assert(b2l_spi_handle(320) && calls == 1 && last == 320 && b2l_spi_count(320, &off) == 1 && !off);
	/* unasked ones, and one asked in between: the line stays on */
	asked = 0;
	for (unsigned i = 0; i < B2L_SPI_STRAYS - 1; i++) assert(b2l_spi_handle(320));
	assert(on(320));
	asked = 1; b2l_spi_handle(320); asked = 0;
	for (unsigned i = 0; i < B2L_SPI_STRAYS - 1; i++) b2l_spi_handle(320);
	assert(on(320));
	/* a line stuck high: off, and said */
	b2l_spi_handle(320);
	assert(!on(320) && b2l_spi_count(320, &off) == 2 * B2L_SPI_STRAYS + 1 && off);
	/* tried again: on, with a clean count; one that is on is left alone; one still stuck goes off once more */
	assert(b2l_spi_again(320) && on(320) && !b2l_spi_again(320) && !b2l_spi_again(299) && !on(299));
	b2l_spi_count(320, &off);
	assert(!off && dist[(0x280 + 4 * (320 / 32)) / 4] == 1u << (320 % 32));
	for (unsigned i = 0; i < B2L_SPI_STRAYS - 1; i++) b2l_spi_handle(320);
	assert(on(320));
	b2l_spi_handle(320);
	assert(!on(320) && b2l_spi_again(320) && on(320));
	/* a line of nobody: turned off the first time, no panic */
	enabled[299 / 32] |= 1u << (299 % 32);
	assert(b2l_spi_handle(299) && !on(299) && b2l_spi_unknown == 1 && b2l_spi_count(299, &off) == 0 && !off);
	/* the secure world's */
	secure[370 / 32] |= 1u << (370 % 32);
	assert(b2l_spi_attach(370, handler, &calls) == KERN_FAILURE && !on(370));
	for (unsigned i = 0; i < B2L_SPI_SLOTS - 2; i++) assert(b2l_spi_attach(400 + i, handler, &calls) == KERN_SUCCESS);
	assert(b2l_spi_attach(450, handler, &calls) == KERN_RESOURCE_SHORTAGE && !on(450));
	puts("device interrupts: ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.c", Path(d) / "t"
    c.write_text(SRC)
    subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(ROOT / "xnu-overlay/pexpert/arm"), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
